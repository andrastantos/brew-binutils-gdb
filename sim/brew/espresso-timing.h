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

#ifndef ESPRESSO_TIMING_H
#define ESPRESSO_TIMING_H

#include <stdbool.h>
#include <stdint.h>

struct espresso_timing;

/* How an instruction ends in an exception.  */
enum
{
  ESPRESSO_TIMING_EXC_NONE,
  ESPRESSO_TIMING_EXC_EXEC,       /* raised in its decode cycle (swi, unknown instruction) */
  ESPRESSO_TIMING_EXC_FETCH,      /* a word of it was fetched with an access violation */
  ESPRESSO_TIMING_EXC_MEM,        /* raised by the memory unit (unaligned access, data access violation) */
  ESPRESSO_TIMING_EXC_INTERRUPT   /* not an instruction: an interrupt taken in TASK mode */
};

/* What the functional simulator did with one instruction, in program order.  */
typedef struct
{
  uint32_t pc;          /* logical address of the instruction */
  uint32_t next_pc;     /* logical address of the next instruction executed */
  uint16_t insn;        /* its first 16-bit word */
  uint8_t len;          /* length in bytes: 2, 4 or 6 */
  uint8_t exc;          /* ESPRESSO_TIMING_EXC_* */
  bool taken;           /* it redirected fetch (written PC, mode change, exception) */
  bool task_mode;       /* executed in TASK mode */
  bool next_task_mode;  /* the next instruction's mode */
  bool has_mem;         /* it accessed data memory (false for a failing memsc)... */
  uint32_t mem_addr;    /* ...at this logical address */
  uint32_t pmem_base;   /* TASK-mode translation: csr_pmem_base / csr_dmem_base (byte addresses) */
  uint32_t dmem_base;
  uint32_t pmem_limit;  /* TASK-mode fetch protection: csr_pmem_limit (byte address) */
  uint32_t bus_cfg;     /* bus_if_cfg_reg after the instruction */
  uint64_t at_cycle;    /* an interrupt: the cycle it is requested */
} espresso_timing_insn;

/* Statistics, in cycles unless noted.  */
typedef struct
{
  uint64_t cycles;          /* total, until the last instruction retired */
  uint64_t insns;           /* instructions retired (interrupts included) */
  uint64_t stall_branch;    /* decode waiting for the first instruction after a redirect */
  uint64_t stall_fetch;     /* decode waiting for instruction words otherwise */
  uint64_t stall_mem;       /* cycles of loads, stores and memory-indirect jumps before they retire */
  uint64_t stall_mult;      /* cycles of multiplies before they retire */
  uint64_t stall_other;     /* other multi-cycle instructions (CSR writes, woi's first cycle) */
  uint64_t stall_woi;       /* woi waiting for an interrupt */
  uint64_t fetch_beats;     /* 16-bit words fetched (count) */
  uint64_t fetch_dropped;   /* fetched words a redirect threw away (count) */
  uint64_t mem_beats;       /* 16-bit data transfers (count) */
  uint64_t refresh;         /* DRAM refresh cycles */
  uint64_t resyncs;         /* times the model gave up on an instruction (count) */
} espresso_timing_stats;

/* Creates a model.  With ESPRESSO_MEMORY_MAP, addresses decode as on the
   Espresso system (bits 27..26 zero select the 8-bit non-DRAM bus, bits
   31..28 give its wait states); otherwise all memory is DRAM.  WAKE_CYCLE
   gives the first cycle >= CYCLE in which an interrupt is requested (for
   woi; CYCLE if none can come).  */
extern struct espresso_timing *espresso_timing_new (bool espresso_memory_map,
                                                     uint64_t (*wake_cycle) (void *ctx, uint64_t cycle), void *ctx);
extern void espresso_timing_free (struct espresso_timing *t);

/* Feeds the next executed instruction (or interrupt) and runs the model
   until it retires.  Returns the cycle it retired, counted from reset (the
   Espresso test bench's trace numbers cycles from the start of simulation,
   a constant offset from these).  */
extern uint64_t espresso_timing_step (struct espresso_timing *t, const espresso_timing_insn *insn);

/* The last cycle in which the instruction after the one last fed, whose
   first word is INSN, is still in decode (it leaves it in that cycle, or
   raises an exception there): an interrupt requested by then is taken in
   its place.  */
extern uint64_t espresso_timing_decode_cycle (struct espresso_timing *t, uint16_t insn);

/* Sets where the instruction last fed went next, once the functional
   simulator knows (after an exception).  */
extern void espresso_timing_set_next_pc (struct espresso_timing *t, uint32_t pc, uint32_t next_pc,
                                         bool next_task_mode);

extern const espresso_timing_stats *espresso_timing_get_stats (struct espresso_timing *t);

#endif
