/* Cycle model of the Espresso core (--timing=espresso).

This file is part of GDB, the GNU debugger.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.  */

/* A cycle-by-cycle port of the control logic of the Espresso RTL
   (anachron rtl/espresso/rtl, documented in docs/cpu_espresso: uarch.rst,
   instruction_timing.rst, impl_bus.rst), in its default configuration:
   8-word fetch queue, bursts of at least 4 words, 4 multiplier bits per
   step, refresh generator, no DMA or split-bus traffic.

   The core has two stages.  Fetch (fetch.py) bursts instruction words into
   the queue; execute (execute.py) decodes the instruction at the head of
   the queue and completes it in the same cycle, unless it is a load, a
   store or a memory-indirect jump (memory unit, mem_unit.py), a multiply
   (8 steps), a CSR write (two cycles) or woi.  A taken branch, a mode
   change or an exception redirects fetch and empties the queue.  Both share
   the bus interface (bus_if.py): DRAM page-mode bursts, 8-bit non-DRAM
   cycles with wait states, refresh cycles.

   Execute runs only the instructions the functional simulator executed, in
   order, so the model needs no instruction memory: the queue is a count of
   words (wrong-path words matter only as bus traffic).  Each register is
   computed for the next cycle from the current ones, as in the RTL.

   Not modelled: DMA and split-bus requests (no peripherals), external wait
   states (n_wait), an interrupt arriving while an instruction waits for its
   words (the functional simulator decides at instruction boundaries).  */

#include <stdlib.h>
#include <string.h>

#include "espresso-timing.h"

enum { QUEUE_WORDS = 8, MIN_BURST = 4, MUL_STEPS = 8 };

enum ex_state { EX_EXEC, EX_MEM, EX_MUL, EX_WOI, EX_CSRW };

enum bus_state
{
  B_IDLE, B_FIRST, B_MIDDLE, B_PRECHARGE, B_NR_FIRST, B_NR_WAIT, B_NR_DUAL, B_NR_DUAL_FIRST, B_NR_DUAL_WAIT,
  B_NR_LAST, B_REFRESH
};

enum owner { OWN_FETCH, OWN_DATA, OWN_REFRESH };

/* The core's registers that the model needs.  */
typedef struct
{
  /* fetch */
  uint32_t fetch_addr;      /* logical word address */
  bool fetch_task;          /* the stream's mode (for its translation) */
  int count, inflight, drop;
  uint32_t av;              /* queue words fetched with an access violation: bit i = i-th from the head */
  bool bursting, gap;
  /* execute */
  enum ex_state ex;
  uint64_t woi_wake;        /* the cycle a waiting woi completes */
  uint32_t maddr;           /* physical byte address of the access */
  int mbeat, mrsp, mul_cnt;
  /* bus interface */
  enum bus_state bus;
  enum owner owner;
  bool rnw, nr_16bit;
  int ws, ws_store;
  bool fetch_rsp, data_rsp;
  /* refresh generator */
  int rtimer, owed;
  uint32_t rrow;
  uint32_t cfg;             /* bus_if_cfg_reg */
} regs;

struct espresso_timing
{
  bool map;                 /* Espresso's memory map */
  uint64_t (*wake_cycle) (void *ctx, uint64_t cycle);
  void *ctx;
  bool started;
  regs r, n;                /* this cycle's registers, the next cycle's */
  uint64_t cycle;
  espresso_timing_insn rec; /* the instruction at the head of the queue */
  bool pending;             /* rec retired in this cycle; the clock edge is still to come */
  bool left_decode;         /* rec left decode in the last cycle evaluated */
  bool redirected;          /* no instruction retired since the last redirect */
  uint32_t pmem_base, pmem_limit;
  espresso_timing_stats stats;
};

/* ---- the instruction at the head, decoded as decode.py */

typedef struct
{
  int words;
  bool is_mem, is_mul, is_woi, is_csr_wr, is_store, is_sc;
  int msize;                /* 0: 8, 1: 16, 2: 32 bits */
} decoded;

static decoded
decode (uint16_t w, int len)
{
  int fd = w >> 12, fc = (w >> 8) & 0xf, fb = (w >> 4) & 0xf, fa = w & 0xf;
  bool d_f = fd == 0xf, b_f = fb == 0xf, a_f = fa == 0xf;
  bool alu = !d_f && fc < 0xc;
  bool c0 = alu && fc == 0;
  bool tiny_st = !d_f && fc == 0xc, tiny_ld = !d_f && fc == 0xd;
  bool lsg = !d_f && (fc == 0xe || fc == 0xf) && fb >= 4 && !(fc == 0xe && a_f);
  bool ld = lsg && (fb == 4 || fb == 5 || fb == 6 || fb == 7 || fb == 0xc || fb == 0xd);
  bool st = lsg && (fb == 8 || fb == 9 || fb == 0xa || fb == 0xb);
  bool ind = lsg && fb == 0xe && (fd == 2 || fd == 3 || fd == 4);
  decoded d;

  d.words = len / 2;
  d.is_woi = c0 && (w & 0xfff) == 0 && fd == 9;
  d.is_csr_wr = c0 && b_f && fa == 9;
  d.is_mul = alu && fc == 9 && !(a_f && b_f);
  d.is_mem = ld || st || tiny_ld || tiny_st || ind;
  d.is_store = st || tiny_st;
  d.is_sc = st && fb == 0xb;
  d.msize = (tiny_ld || tiny_st || ind || (fb & 3) == 3) ? 2 : (fb & 3);
  return d;
}

/* ---- addresses */

/* TASK-mode translation (fetch.py, mem_unit.py): byte address bits 27..10
   plus the base, bits 31..28 (wait states) and 9..0 unchanged.  */
static uint32_t
translate (uint32_t a, uint32_t base)
{
  return (a & 0xf00003ffu) | ((((a >> 10) + (base >> 10)) & 0x3ffff) << 10);
}

/* Non-DRAM: word-address bits 26..25 (byte 27..26) == nram_base (0).  */
static bool
is_nram (const struct espresso_timing *t, uint32_t wa)
{
  return t->map && ((wa >> 25) & 3) == 0;
}

static void
reset (struct espresso_timing *t, const espresso_timing_insn *insn)
{
  memset (&t->r, 0, sizeof (t->r));
  t->r.fetch_addr = insn->pc >> 1;
  t->r.fetch_task = insn->task_mode;
  t->r.cfg = 0x80;
  t->redirected = true;
  t->cycle = 0;
}

struct espresso_timing *
espresso_timing_new (bool espresso_memory_map, uint64_t (*wake_cycle) (void *ctx, uint64_t cycle), void *ctx)
{
  struct espresso_timing *t = calloc (1, sizeof (*t));

  t->map = espresso_memory_map;
  t->wake_cycle = wake_cycle;
  t->ctx = ctx;
  return t;
}

void
espresso_timing_free (struct espresso_timing *t)
{
  free (t);
}

/* One cycle: computes the next registers (t->n) from the current ones and
   returns true if the instruction at the head retires in it.  */
static bool
eval (struct espresso_timing *t)
{
  const regs *r = &t->r;
  regs *n = &t->n;
  const espresso_timing_insn *rec = &t->rec;
  decoded d = decode (rec->insn, rec->len);
  bool interrupt = rec->exc == ESPRESSO_TIMING_EXC_INTERRUPT;
  /* a memory-unit exception on an instruction that has no access is raised at decode */
  int exc_kind = rec->exc == ESPRESSO_TIMING_EXC_MEM && !d.is_mem ? ESPRESSO_TIMING_EXC_EXEC : rec->exc;

  bool retire;

  /* ---- execute: what the head does this cycle */
  bool in_exec = r->ex == EX_EXEC, in_mem = r->ex == EX_MEM, in_mul = r->ex == EX_MUL;
  bool start_ex = in_exec && r->count != 0 && !interrupt;
  bool ready = start_ex && r->count >= d.words;
  bool av_inst = (r->av & 1) || (d.words != 1 && (r->av & 2)) || (d.words == 3 && (r->av & 4));
  bool av_exc = start_ex && ((r->av & 1) || (ready && av_inst));
  bool exc_exec = (in_exec && interrupt && t->cycle >= rec->at_cycle) || av_exc
                  || (ready && (exc_kind == ESPRESSO_TIMING_EXC_EXEC || exc_kind == ESPRESSO_TIMING_EXC_FETCH));
  bool go = ready && !exc_exec;
  bool to_mem = go && d.is_mem, to_mul = go && d.is_mul;
  bool to_woi = go && d.is_woi, to_csrw = go && d.is_csr_wr;
  bool single = go && !d.is_mem && !d.is_mul && !d.is_woi && !d.is_csr_wr;

  /* memory unit */
  bool mem_fault = in_mem && exc_kind == ESPRESSO_TIMING_EXC_MEM;
  bool sc_fail = in_mem && d.is_sc && !rec->has_mem && !mem_fault;
  int last_beat = d.msize == 2 ? 1 : 0;
  bool data_valid = in_mem && !mem_fault && !sc_fail && r->mbeat <= last_beat;
  uint32_t data_addr = ((r->maddr >> 1) + r->mbeat) & 0x7fffffff;
  bool data_rnw = !d.is_store;
  bool data_16 = d.msize != 0;
  bool hold = in_mem;

  /* ---- fetch */
  uint32_t fetch_phys = r->fetch_task ? translate (r->fetch_addr << 1, t->pmem_base) >> 1 : r->fetch_addr;
  bool fetch_av = r->fetch_task && ((r->fetch_addr >> 9) & 0x3ffff) > ((t->pmem_limit >> 10) & 0x3ffff);
  int room = QUEUE_WORDS - r->count - r->inflight;
  bool page_end = (r->fetch_addr & 0xff) == 0xff;
  bool can_start = room >= MIN_BURST && !hold && !r->gap;
  bool shortq = r->count + r->inflight < 4;
  bool can_continue = room != 0 && (!hold || shortq);
  bool fetch_valid = (r->bursting ? can_continue : can_start) && !fetch_av;
  /* a violating fetch needs no bus: one AV word a cycle, after the words requested before it */
  bool av_push = fetch_av && !r->bursting && room != 0 && r->inflight == 0;

  /* ---- bus interface */
  bool idle = r->bus == B_IDLE;
  bool refresh_off = (r->cfg >> 8) & 1;
  bool refresh_req = r->owed != 0 && !refresh_off;
  enum owner owner = idle ? (refresh_req ? OWN_REFRESH : data_valid ? OWN_DATA : OWN_FETCH) : r->owner;
  bool req_waiting = owner == OWN_FETCH ? fetch_valid : owner == OWN_DATA ? data_valid : true;
  uint32_t req_addr = owner == OWN_FETCH ? fetch_phys : owner == OWN_DATA ? data_addr : 0;
  bool is_refresh = owner == OWN_REFRESH;
  bool req_nram = !is_refresh && is_nram (t, req_addr);
  /* (the row-setup rule, row_gate, holds a cycle from idle only if its
     request changes after Q3 of the cycle, which never happens at cycle level) */
  bool req_valid = req_waiting;
  bool accept_states = idle || r->bus == B_FIRST || r->bus == B_MIDDLE;
  bool start = idle && req_valid;
  bool accept = req_valid && accept_states && !is_refresh;
  bool fetch_accept = accept && owner == OWN_FETCH;
  bool data_accept = accept && owner == OWN_DATA;
  bool waiting = r->ws != 0;              /* n_wait never asserted */
  bool rnw = start ? (owner == OWN_DATA ? data_rnw : true) : r->rnw;
  bool nr_16bit = start ? (req_nram && (owner == OWN_FETCH || data_16)) : r->nr_16bit;
  enum bus_state next = r->bus;

  *n = *r;
  switch (r->bus)
    {
    case B_IDLE:
      if (req_valid)
        next = is_refresh ? B_REFRESH : req_nram ? B_NR_FIRST : B_FIRST;
      break;
    case B_FIRST:
    case B_MIDDLE:
      next = req_valid ? B_MIDDLE : B_PRECHARGE;
      break;
    case B_PRECHARGE: next = B_IDLE; break;
    case B_NR_FIRST: next = B_NR_WAIT; break;
    case B_NR_WAIT:
      if (!waiting)
        next = r->nr_16bit ? B_NR_DUAL : B_NR_LAST;
      break;
    case B_NR_DUAL: next = B_NR_DUAL_FIRST; break;
    case B_NR_DUAL_FIRST: next = B_NR_DUAL_WAIT; break;
    case B_NR_DUAL_WAIT:
      if (!waiting)
        next = B_NR_LAST;
      break;
    case B_NR_LAST: next = B_IDLE; break;
    case B_REFRESH: next = B_IDLE; break;
    }
  n->bus = next;
  if (idle)
    n->owner = owner;
  n->rnw = rnw;
  if (start)
    {
      n->nr_16bit = nr_16bit;
      n->ws_store = (((req_addr >> 27) & 0xf) - 1) & 0xf;
    }
  {
    bool waiting_state = r->bus == B_NR_WAIT || r->bus == B_NR_DUAL_WAIT;
    if (start)
      n->ws = (((req_addr >> 27) & 0xf) - 1) & 0xf;
    else if (r->ws != 0)
      n->ws = r->ws - waiting_state;
    else
      n->ws = r->bus == B_NR_DUAL ? r->ws_store : 0;
  }
  {
    bool read_beat = (r->bus == B_FIRST || r->bus == B_MIDDLE
                      || (r->bus == B_NR_WAIT && !waiting && !r->nr_16bit)
                      || (r->bus == B_NR_DUAL_WAIT && !waiting)) && r->rnw;
    n->fetch_rsp = read_beat && r->owner == OWN_FETCH;
    n->data_rsp = read_beat && r->owner == OWN_DATA;
  }
  /* refresh generator */
  {
    bool tick = r->rtimer == 0;
    bool done = r->bus == B_REFRESH;
    n->rtimer = tick ? (int)((r->cfg - 1) & 0xff) : r->rtimer - 1;
    n->owed = refresh_off ? 0 : r->owed + (tick && r->owed != 3) - done;
    if (done)
      {
        n->rrow = (r->rrow + 1) & 0x7ff;
        ++t->stats.refresh;
      }
  }

  {
    /* ---- execute: completion */
    bool store_done = in_mem && d.is_store && data_accept && r->mbeat == last_beat;
    bool load_done = in_mem && !d.is_store && r->data_rsp && r->mrsp == last_beat;
    bool mul_done = in_mul && r->mul_cnt == MUL_STEPS - 1;
    bool woi_done = r->ex == EX_WOI && t->cycle >= r->woi_wake;
    bool done = single || (in_mem && (store_done || load_done || sc_fail)) || mul_done || woi_done
                || r->ex == EX_CSRW;
    bool exc = exc_exec || mem_fault;
    bool redirect = (done || exc) && rec->taken;
    int pop = done && !exc ? d.words : 0;

    retire = done || exc;
    t->left_decode = go || exc_exec;

    switch (r->ex)
      {
      case EX_EXEC:
        n->ex = to_mem ? EX_MEM : to_mul ? EX_MUL : to_woi ? EX_WOI : to_csrw ? EX_CSRW : EX_EXEC;
        break;
      case EX_MEM:
        if (mem_fault || sc_fail || store_done || load_done)
          n->ex = EX_EXEC;
        break;
      case EX_MUL:
        if (mul_done)
          n->ex = EX_EXEC;
        break;
      case EX_WOI:
        if (woi_done)
          n->ex = EX_EXEC;
        break;
      default:
        n->ex = EX_EXEC;
        break;
      }
    if (to_woi)
      n->woi_wake = t->wake_cycle (t->ctx, t->cycle + 1);
    if (to_mem)
      n->maddr = rec->task_mode ? translate (rec->mem_addr, rec->dmem_base) : rec->mem_addr;
    n->mbeat = to_mem ? 0 : in_mem ? r->mbeat + data_accept : 0;
    n->mrsp = to_mem ? 0 : (in_mem && r->data_rsp) ? 1 : r->mrsp;
    n->mul_cnt = in_mul ? r->mul_cnt + 1 : 0;

    /* ---- fetch: next state (a redirect's target is applied at the edge) */
    {
      bool push = ((r->fetch_rsp && r->drop == 0) || av_push) && !redirect;
      bool next_bursting = !redirect && fetch_accept && !page_end;
      n->fetch_addr = fetch_accept || av_push ? (r->fetch_addr + 1) & 0x7fffffff : r->fetch_addr;
      n->inflight = r->inflight + fetch_accept - r->fetch_rsp;
      n->drop = redirect ? n->inflight : (r->fetch_rsp && r->drop != 0) ? r->drop - 1 : r->drop;
      n->bursting = next_bursting;
      n->gap = (r->bursting || fetch_accept) && !next_bursting;
      n->count = redirect ? 0 : r->count + push - pop;
      n->av = redirect ? 0 : (r->av >> pop) | ((uint32_t)(push && av_push) << (r->count - pop));
      t->stats.fetch_beats += fetch_accept;
      t->stats.fetch_dropped += r->fetch_rsp && (r->drop != 0 || redirect);
      if (redirect)
        t->stats.fetch_dropped += r->count;
    }
    t->stats.mem_beats += data_accept;

    /* ---- where this cycle went */
    if (retire)
      ++t->stats.insns;
    else if (in_mem || to_mem)
      ++t->stats.stall_mem;
    else if (in_mul || to_mul)
      ++t->stats.stall_mult;
    else if (r->ex == EX_WOI)
      ++t->stats.stall_woi;
    else if (go)
      ++t->stats.stall_other;
    else if (t->redirected)
      ++t->stats.stall_branch;
    else
      ++t->stats.stall_fetch;
  }
  return retire;
}

/* The clock edge: the next registers become the current ones.  */
static void
edge (struct espresso_timing *t, bool retired)
{
  if (retired)
    {
      if (t->rec.taken)
        {
          t->n.fetch_addr = t->rec.next_pc >> 1;
          t->n.fetch_task = t->rec.next_task_mode;
        }
      t->redirected = t->rec.taken;
      t->n.cfg = t->rec.bus_cfg & 0x1fff;
    }
  t->r = t->n;
  ++t->cycle;
}

uint64_t
espresso_timing_step (struct espresso_timing *t, const espresso_timing_insn *insn)
{
  if (!t->started)
    {
      reset (t, insn);
      t->started = true;
    }
  if (t->pending)
    {
      edge (t, true);
      t->pending = false;
    }
  t->rec = *insn;
  t->pmem_base = insn->pmem_base;
  t->pmem_limit = insn->pmem_limit;
  for (int guard = 0; guard < 100000; ++guard)
    {
      if (eval (t))
        {
          t->pending = true;
          t->stats.cycles = t->cycle + 1;
          return t->cycle;
        }
      edge (t, false);
    }
  /* Can't happen: every instruction retires.  Restart the stream.  */
  ++t->stats.resyncs;
  t->r.ex = EX_EXEC;
  t->n = t->r;
  t->pending = true;
  t->rec.taken = true;
  return t->cycle;
}

uint64_t
espresso_timing_decode_cycle (struct espresso_timing *t, uint16_t insn)
{
  struct espresso_timing c = *t;
  int len = 2;

  if (!c.started)
    return 0;
  if (c.pending)
    edge (&c, true);
  c.pending = false;
  /* (the length as brew_insn_len: a word that needs field E, decode.py) */
  {
    int fd = insn >> 12, fc = (insn >> 8) & 0xf, fb = (insn >> 4) & 0xf, fa = insn & 0xf;
    bool d_f = fd == 0xf, c_f = fc == 0xf, b_f = fb == 0xf, a_f = fa == 0xf;
    bool needs_e = d_f || (c_f && (!b_f || a_f)) || (fc == 0xe && a_f) || (fc < 0xc && (b_f || a_f));
    len = !needs_e ? 2 : (!d_f && a_f) ? 4 : 6;
  }
  memset (&c.rec, 0, sizeof (c.rec));
  c.rec.insn = insn;
  c.rec.len = len;
  for (int guard = 0; guard < 100000; ++guard)
    {
      eval (&c);
      if (c.left_decode)
        return c.cycle;
      edge (&c, false);
    }
  return c.cycle;
}

void
espresso_timing_set_next_pc (struct espresso_timing *t, uint32_t pc, uint32_t next_pc, bool next_task_mode)
{
  if (t->pending && t->rec.pc == pc)
    {
      t->rec.next_pc = next_pc;
      t->rec.next_task_mode = next_task_mode;
      t->rec.taken = true;
    }
}

const espresso_timing_stats *
espresso_timing_get_stats (struct espresso_timing *t)
{
  return &t->stats;
}
