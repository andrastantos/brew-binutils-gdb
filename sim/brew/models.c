#include "defs.h"

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>
#include <utime.h>
#include <time.h>
#if ! defined __MINGW32__
#include <sys/times.h>
#endif // __MINGW32__
#include <sys/ioctl.h>
#if ! defined __MINGW32__
#include <sys/random.h>
#endif
#include <termios.h>
#include <errno.h>
#include <math.h>

#include "defs.h"

#define basename basename
#include "bfd.h"
#undef basename

#include "libiberty.h"
#include "sim/sim.h"
#include "sim/callback.h"

#include "sim-main.h"
#include "sim-base.h"
#include "sim-options.h"
#include "sim-io.h"
#include "sim-signal.h"
#include "models.h"
#include "sim-hw.h"
#include "opcode/brew-abi.h"
#include "newlib_syscalls.h"
#include "newlib_stat.h"
#include "brew-calls.h"

typedef enum {
  acc_read,
  acc_write,
  acc_exec,
} brew_access_modes;

typedef void (*v2p_addr_ftype)(sim_cpu *scpu, uint32_t v_addr, brew_access_modes access_mode, uint32_t *p_addr);

static const uint16_t BREW_CSR_MARCH                   = 0x8000;
static const uint16_t BREW_CSR_CAPABILITY              = 0x8001;
// csr_capability bits (brew/docs_src/csrs.rst); FP_SUPPORT is bit 0
static const uint32_t BREW_CAPABILITY_MUL_SUPPORT        = 1 << 1;
static const uint32_t BREW_CAPABILITY_SHIFT_SUPPORT      = 1 << 2;
static const uint16_t BREW_CSR_FPSTAT                  = 0x8010;

static const uint16_t BREW_CSR_ECAUSE                  = 0x0000;
static const uint16_t BREW_CSR_EADDR                   = 0x0001;

static const uint16_t ESPRESSO_CSR_PMEM_BASE_REG       = 0x0080;
static const uint16_t ESPRESSO_CSR_PMEM_LIMIT_REG      = 0x0081;
static const uint16_t ESPRESSO_CSR_DMEM_BASE_REG       = 0x0082;
static const uint16_t ESPRESSO_CSR_DMEM_LIMIT_REG      = 0x0083;

// The Espresso core's CSRs (anachron docs/cpu_espresso/csr_summary.rst; RTL
// rtl/espresso/rtl: bus_if.py, dma.py, timer.py, split_bus.py). Below 0x8000
// they are SCHEDULER-only. There are no event counters (0x8100...: unused).
static const uint16_t ESPRESSO_CSR_BUS_IF_CFG_REG      = 0x0200; // bits 12..0, reset 0x80
static const uint32_t ESPRESSO_BUS_IF_CFG_MASK         = 0x1fff;
static const uint16_t ESPRESSO_CSR_DMA_BASE            = 0x0300; // + 4i: addr, limit, config, status
static const uint16_t ESPRESSO_CSR_DMA_INT_STAT        = 0x0310;
static const uint32_t ESPRESSO_DMA_CONFIG_MASK         = 0x7f;
static const int      ESPRESSO_DMA_CHANNELS            = 4;      // the default build
static const uint16_t ESPRESSO_CSR_TIMER_VAL_LIMIT     = 0x0400;
static const uint16_t ESPRESSO_CSR_TIMER_INT_STATUS    = 0x0401;
static const uint16_t ESPRESSO_CSR_TIMER_CTRL          = 0x0402;
static const uint16_t ESPRESSO_CSR_SPLTBUS_CFG         = 0x0500;

static const uint32_t ANACHRON_IO_GPIO_BASE     = 0x00010000;
static const uint32_t ANACHRON_IO_APB_BASE      = 0x00020000;

// The I/O map follows the Anachron FPGA system (anachron/rtl/espresso:
// fpga_system.py and the APB decode in anacron_fpga/fpga_top.sv). GPIO3 and
// GPIO4 aren't wired to pins on the boards; the RTL test bench (sim_top.sv)
// prints every byte written to GPIO3 and ends the simulation on a write to
// GPIO4, printing the value as the exit code. The simulator does the same:
// GPIO3 prints, and the simulator control device (dv-brew_simctl.c) takes
// GPIO4's place.
static const uint32_t ANACHRON_UART_BASE        = ANACHRON_IO_APB_BASE + 0x0000; // default for --console-base
static const uint32_t ANACHRON_UART_SIZE        = 5;

static const uint32_t ANACHRON_GPIO_3_BASE      = ANACHRON_IO_APB_BASE + 0x0100;
static const uint32_t ANACHRON_GPIO_3_SIZE      = 1;

static const uint32_t ANACHRON_GPIO_4_BASE      = ANACHRON_IO_APB_BASE + 0x0200; // default for --simctl-base
static const uint32_t BREW_SIMCTL_SIZE          = 4;

static const uint32_t ANACHRON_GPIO_INT_BASE    = ANACHRON_IO_GPIO_BASE + 0x2000;
static const uint32_t ANACHRON_GPIO_INT_SIZE    = 1;

enum {
  OPTION_ESPRESSO_ROM_FILE = OPTION_START,
  OPTION_CONSOLE_BASE,
  OPTION_SIMCTL_BASE,
  OPTION_TIMING,
  OPTION_NO_MULTIPLY,
  OPTION_NO_SHIFT,
  OPTION_SCHEDULER_EXCEPTIONS,
};



static int marshal_o_flags_from_sim(int oflags)
{
  #define  NEWLIB_O_RDONLY    0x000000
  #define  NEWLIB_O_WRONLY    0x000001
  #define  NEWLIB_O_RDWR      0x000002
  #define  NEWLIB_O_APPEND    0x000008
  #define  NEWLIB_O_CREAT     0x000200
  #define  NEWLIB_O_TRUNC     0x000400
  #define  NEWLIB_O_EXCL      0x000800
  #define  NEWLIB_O_SYNC      0x002000
  #define  NEWLIB_O_NONBLOCK  0x004000
  #define  NEWLIB_O_NOCTTY    0x008000
  #define  NEWLIB_O_CLOEXEC   0x040000
  #define  NEWLIB_O_NOFOLLOW  0x100000
  #define  NEWLIB_O_DIRECTORY 0x200000
  //#define  NEWLIB_O_EXEC      0x400000 - no direct equivalent on host?
  int ret_val = 0;
  if ((oflags & NEWLIB_O_RDONLY) != 0)    ret_val |= O_RDONLY;
  if ((oflags & NEWLIB_O_WRONLY) != 0)    ret_val |= O_WRONLY;
  if ((oflags & NEWLIB_O_RDWR) != 0)      ret_val |= O_RDWR;
  if ((oflags & NEWLIB_O_APPEND) != 0)    ret_val |= O_APPEND;
  if ((oflags & NEWLIB_O_CREAT) != 0)     ret_val |= O_CREAT;
  if ((oflags & NEWLIB_O_TRUNC) != 0)     ret_val |= O_TRUNC;
  if ((oflags & NEWLIB_O_EXCL) != 0)      ret_val |= O_EXCL;
  if ((oflags & NEWLIB_O_SYNC) != 0)      ret_val |= O_SYNC;
  if ((oflags & NEWLIB_O_NONBLOCK) != 0)  ret_val |= O_NONBLOCK;
  if ((oflags & NEWLIB_O_NOCTTY) != 0)    ret_val |= O_NOCTTY;
  if ((oflags & NEWLIB_O_CLOEXEC) != 0)   ret_val |= O_CLOEXEC;
  if ((oflags & NEWLIB_O_NOFOLLOW) != 0)  ret_val |= O_NOFOLLOW;
  if ((oflags & NEWLIB_O_DIRECTORY) != 0) ret_val |= O_DIRECTORY;
  return ret_val;
}

// These defines are repeated in brew-decode.c. Let's keep the in sync!
#define SIM_REG_T(idx) sim_state->dirty_map |= (1<<(idx)); sim_state->reg[idx]
#define MAKE_INT(l0, type) (brew_typed_reg) { l0, type }

// A syscall returns the new value of errno in $lr (BREW_REG_SYSCALL_ERRNO;
// see "Syscalls" in brew/docs_src/abi.rst): libgloss's stubs load errno into
// $lr before the syscall and store $lr back after it. The value must be
// newlib's number for the error, not the host's: they differ above ERANGE
// (34), e.g. ENOSYS is 38 on Linux and 88 in newlib.
#define SET_ERRNO(value) { SIM_REG_T(BREW_REG_SYSCALL_ERRNO) = MAKE_INT(host_to_newlib_errno(sd, value), BREW_REG_TYPE_INT32); }

// Translates a host errno value to newlib's, using the sim's errno map
// (sim/common/target-newlib-errno.c, the default for every sim).
static uint32_t host_to_newlib_errno(SIM_DESC sd, int host_errno)
{
  int target_errno = cb_host_to_target_errno(STATE_CALLBACK(sd), host_errno);
  // The map returns 0 for a host error newlib has no name for; report EIO.
  return target_errno != 0 ? target_errno : 5 /* newlib EIO */;
}


// Copies a string from SIM memory to host memory.
// Returns a pointer to the string, WHICH NEEDS TO BE FREE-d
static char *sim_core_read_str(sim_cpu *scpu, uint32_t vma)
{
  size_t alloc_size = 1024;
  char *str = (char *)malloc(alloc_size);
  size_t str_len = 0;
  char *c = str;
  SIM_DESC sd = CPU_STATE(scpu);

  SIM_ASSERT(str != NULL);
  do
    {
      *c = sim_core_read_1(scpu, CPU_PC_GET(scpu), read_map, vma);
      if (*c == 0)
        break;
      ++c;
      ++str_len;
      ++vma;
      if (str_len >= alloc_size)
        {
          alloc_size *= 2;
          str = (char *)realloc(str, alloc_size);
          SIM_ASSERT(str != NULL);
          c = str+str_len;
        }
    } while (true);
  return str;
}


// newlib (brew-none-elf) layouts of the time-related syscall structures;
// see brew/abi/abi-layout.c. 64-bit fields are only 4-byte aligned.
#define NEWLIB_TIME_T_SIZE           8
#define NEWLIB_TIMEVAL_TV_SEC        0  // time_t
#define NEWLIB_TIMEVAL_TV_USEC       8  // suseconds_t (long)
#define NEWLIB_TIMEZONE_MINUTESWEST  0  // int
#define NEWLIB_TIMEZONE_DSTTIME      4  // int
#define NEWLIB_TMS_UTIME             0  // clock_t (unsigned long)
#define NEWLIB_TMS_STIME             4
#define NEWLIB_TMS_CUTIME            8
#define NEWLIB_TMS_CSTIME           12
#define NEWLIB_CLOCKS_PER_SEC     1000

// Writes the low 'size' bytes of 'value' to SIM memory in the target's
// (little-endian) byte order, with no alignment requirement.
static void sim_write_le(SIM_DESC sd, sim_cpu *scpu, uint32_t vma, uint64_t value, unsigned size)
{
  uint8_t bytes[8];
  SIM_ASSERT(size <= sizeof(bytes));
  for (unsigned i = 0; i < size; ++i)
    bytes[i] = (uint8_t)(value >> (8 * i));
  sim_core_write_buffer(sd, scpu, write_map, bytes, vma, size);
}

// Reads 'size' bytes (at most 8) from SIM memory as a little-endian value.
static uint64_t sim_read_le(SIM_DESC sd, sim_cpu *scpu, uint32_t vma, unsigned size)
{
  uint8_t bytes[8];
  uint64_t value = 0;
  SIM_ASSERT(size <= sizeof(bytes));
  sim_core_read_buffer(sd, scpu, read_map, bytes, vma, size);
  for (unsigned i = size; i-- > 0; )
    value = (value << 8) | bytes[i];
  return value;
}

// newlib's file type bits (newlib/libc/include/sys/stat.h); the permission
// bits are the same everywhere.
#define NEWLIB_S_IFDIR  0040000
#define NEWLIB_S_IFCHR  0020000
#define NEWLIB_S_IFBLK  0060000
#define NEWLIB_S_IFREG  0100000
#define NEWLIB_S_IFLNK  0120000
#define NEWLIB_S_IFSOCK 0140000
#define NEWLIB_S_IFIFO  0010000

static uint32_t marshal_mode_to_sim(mode_t mode)
{
  uint32_t ret_val = mode & 07777;
  if (S_ISDIR(mode))       ret_val |= NEWLIB_S_IFDIR;
  else if (S_ISCHR(mode))  ret_val |= NEWLIB_S_IFCHR;
  else if (S_ISBLK(mode))  ret_val |= NEWLIB_S_IFBLK;
  else if (S_ISREG(mode))  ret_val |= NEWLIB_S_IFREG;
  else if (S_ISFIFO(mode)) ret_val |= NEWLIB_S_IFIFO;
#ifdef S_ISLNK
  else if (S_ISLNK(mode))  ret_val |= NEWLIB_S_IFLNK;
#endif
#ifdef S_ISSOCK
  else if (S_ISSOCK(mode)) ret_val |= NEWLIB_S_IFSOCK;
#endif
  return ret_val;
}

static void sim_write_timespec(SIM_DESC sd, sim_cpu *scpu, uint32_t vma, time_t sec, long nsec)
{
  sim_write_le(sd, scpu, vma + NEWLIB_TIMESPEC_TV_SEC, (uint64_t)(int64_t)sec, NEWLIB_TIME_T_SIZE);
  sim_write_le(sd, scpu, vma + NEWLIB_TIMESPEC_TV_NSEC, (uint32_t)nsec, 4);
}

// Stores a host struct stat as newlib's struct stat at 'vma'. Returns 0, or
// EOVERFLOW (a host errno value) if the file size doesn't fit newlib's
// 32-bit off_t; newlib's other narrow fields (st_dev, st_ino, ... are 16
// bits) are truncated, as no program can rely on them on the simulator.
static int sim_write_stat(SIM_DESC sd, sim_cpu *scpu, uint32_t vma, const struct stat *st)
{
  uint8_t zeros[NEWLIB_STAT_SIZE] = { 0 };

  if (st->st_size > INT32_MAX)
    return EOVERFLOW;
  sim_core_write_buffer(sd, scpu, write_map, zeros, vma, sizeof(zeros));
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_DEV, st->st_dev, 2);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_INO, st->st_ino, 2);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_MODE, marshal_mode_to_sim(st->st_mode), 4);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_NLINK, st->st_nlink, 2);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_UID, st->st_uid, 2);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_GID, st->st_gid, 2);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_RDEV, st->st_rdev, 2);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_SIZE, (uint32_t)st->st_size, 4);
#if ! defined __MINGW32__
  sim_write_timespec(sd, scpu, vma + NEWLIB_STAT_ST_ATIM, st->st_atim.tv_sec, st->st_atim.tv_nsec);
  sim_write_timespec(sd, scpu, vma + NEWLIB_STAT_ST_MTIM, st->st_mtim.tv_sec, st->st_mtim.tv_nsec);
  sim_write_timespec(sd, scpu, vma + NEWLIB_STAT_ST_CTIM, st->st_ctim.tv_sec, st->st_ctim.tv_nsec);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_BLKSIZE, (uint32_t)st->st_blksize, 4);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_BLOCKS, (uint32_t)st->st_blocks, 4);
#else // __MINGW32__: no nanoseconds, st_blksize or st_blocks
  sim_write_timespec(sd, scpu, vma + NEWLIB_STAT_ST_ATIM, st->st_atime, 0);
  sim_write_timespec(sd, scpu, vma + NEWLIB_STAT_ST_MTIM, st->st_mtime, 0);
  sim_write_timespec(sd, scpu, vma + NEWLIB_STAT_ST_CTIM, st->st_ctime, 0);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_BLKSIZE, 512, 4);
  sim_write_le(sd, scpu, vma + NEWLIB_STAT_ST_BLOCKS, (uint32_t)((st->st_size + 511) / 512), 4);
#endif // __MINGW32__
  return 0;
}

#define NEWLIB_TCGETS     0x5401
#define NEWLIB_TCSETS     0x5402
#define NEWLIB_TCSETSW    0x5403
#define NEWLIB_TCSETSF    0x5404
#define NEWLIB_FIONREAD   0x541B
#define NEWLIB_TIOCINQ    NEWLIB_FIONREAD

typedef struct newlib_termios {
    uint32_t c_iflag;     /* input mode flags */
    uint32_t c_oflag;     /* output mode flags */
    uint32_t c_cflag;     /* control mode flags */
    uint32_t c_lflag;     /* local mode flags */
    uint8_t  c_line;      /* line discipline */
    uint8_t  c_cc[32];    /* control characters */
    uint32_t c_ispeed;    /* input speed */
    uint32_t c_ospeed;    /* output speed */
} newlib_termios;

// Signal numbers of newlib (generic BSD numbering, newlib/libc/include/sys/signal.h)
enum {
  NEWLIB_SIGINT  = 2,  NEWLIB_SIGILL  = 4,  NEWLIB_SIGTRAP = 5,  NEWLIB_SIGABRT = 6,
  NEWLIB_SIGFPE  = 8,  NEWLIB_SIGBUS  = 10, NEWLIB_SIGSEGV = 11, NEWLIB_SIGURG  = 16,
  NEWLIB_SIGSTOP = 17, NEWLIB_SIGTSTP = 18, NEWLIB_SIGCONT = 19, NEWLIB_SIGCHLD = 20,
  NEWLIB_SIGTTIN = 21, NEWLIB_SIGTTOU = 22, NEWLIB_SIGXCPU = 24, NEWLIB_SIGWINCH = 28,
  NEWLIB_NSIG    = 32
};

// kill(): the simulated program is the only process there is, so it can only
// signal itself (its own pid, 0 for its process group or -1 for "every
// process"). newlib's raise() runs installed handlers itself and only calls
// kill() for the default action, so deliver that: stop the simulation the way
// the signal would end a native process ('run' then exits with the signal
// number, gdb reports "Program terminated with signal ..."). Never pass the
// call to the host: kill(getpid(), SIGABRT) from abort() would kill the
// simulator itself, which under gdb is gdb.
// Returns the syscall's result (0 or -1) and sets *err on failure.
static int user_mode_kill(SIM_DESC sd, sim_cpu *scpu, int32_t pid, int32_t sig, int *err)
{
  SIM_SIGNAL sim_sig;

  if (pid != (int32_t)getpid() && pid != 0 && pid != -1)
    {
      *err = ESRCH;
      return -1;
    }
  if (sig < 0 || sig >= NEWLIB_NSIG)
    {
      *err = EINVAL;
      return -1;
    }
  switch (sig)
    {
    // Signal 0 only checks that the process exists
    case 0:
    // Ignored by default
    case NEWLIB_SIGURG: case NEWLIB_SIGCONT: case NEWLIB_SIGCHLD: case NEWLIB_SIGWINCH:
    // Stop the process by default; there is no job control to resume it
    case NEWLIB_SIGSTOP: case NEWLIB_SIGTSTP: case NEWLIB_SIGTTIN: case NEWLIB_SIGTTOU:
      return 0;
    case NEWLIB_SIGINT:  sim_sig = SIM_SIGINT;  break;
    case NEWLIB_SIGILL:  sim_sig = SIM_SIGILL;  break;
    case NEWLIB_SIGTRAP: sim_sig = SIM_SIGTRAP; break;
    case NEWLIB_SIGABRT: sim_sig = SIM_SIGABRT; break;
    case NEWLIB_SIGFPE:  sim_sig = SIM_SIGFPE;  break;
    case NEWLIB_SIGBUS:  sim_sig = SIM_SIGBUS;  break;
    case NEWLIB_SIGSEGV: sim_sig = SIM_SIGSEGV; break;
    case NEWLIB_SIGXCPU: sim_sig = SIM_SIGXCPU; break;
    default:
      // Terminates by default, but the sim can't report it as a signal
      // (SIM_SIGNAL has no equivalent): exit with 128 + the signal, as a shell
      // reports a process killed by a signal.
      sim_io_eprintf(sd, "program terminated by signal %d.\n", sig);
      sim_engine_halt(sd, scpu, NULL, sim_pc_get(scpu), sim_exited, 128 + sig);
    }
  sim_engine_halt(sd, scpu, NULL, sim_pc_get(scpu), sim_signalled, sim_sig);
  return 0; // not reached
}

static void user_mode_handle_syscall(SIM_DESC sd, sim_cpu *scpu)
{
  // Syscalls follow normal function-call ABI with the addition that
  // $lr holds the value of 'errno' on entry, and the new value on return
  // (see SET_ERRNO).
  // The ABI declares that $r8...$r14 needs to maintain it's value
  // accross calls. This applies to SYSCALLs too. $sp and $fp need
  // to be preserved as well. $r3...$r7 can change, though it's quite
  // possible that a true executive implementaton would preserve those
  // as well. In the simulator, we'll only override the return value
  // register(s) and preserve all other.
  //
  // The syscall number is held at the 16-bit address after the SYSCALL
  // instruction. This is the address where the PC points to in real HW,
  // but NOT where it points in the simulator.
  // $pc needs to be advanced by 4 prior returning from the SYSCALL
  // into task mode. Again, the simulator - being task-mode only for now -
  // only needs to worry about setting the PC up appropriately.
  //
  // NOTE: there's actually a generic syscall interface in the simulator framework.
  //       This is how it's called:
  //  /* XXX: We don't pass back the actual errno value.  */
  //  gr[RET1] = sim_syscall (cpu, gr[TRAPCODE], gr[PARM1], gr[PARM2], gr[PARM3], gr[PARM4]);
  //
  // I'm not sure how it handles mapping of structures and constant between host
  // and sim. It probably assumes they're the same, which is incorrect with newlib.
  // So, for now, I'll leave this code here.

  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;

  uint16_t syscall_no;
  uint32_t arg1 = sim_state->reg[BREW_REG_ARG0].val;
  uint32_t arg2 = sim_state->reg[BREW_REG_ARG1].val;
  uint32_t arg3 = sim_state->reg[BREW_REG_ARG2].val;
  uint32_t arg4 = sim_state->reg[BREW_REG_ARG3].val;
  char *str1;
  char *str2;
  int ret_val;
  int flags;

  syscall_no = sim_core_read_aligned_2(scpu, sim_state->tpc, exec_map, sim_state->tpc+2);
  sim_state->ntpc = sim_state->tpc + 4; // skip over syscall insn as well as the syscal number before returning.
  switch (syscall_no) {
    case SYS_exit:
      // simulated process terminating: let's terminate too!
      sim_engine_halt(sd, scpu, NULL, sim_pc_get(scpu), sim_exited, arg1);
      //exit(arg1);
      break;
    case SYS_open:
    {
      uint32_t mode;
      str1 = sim_core_read_str(scpu, arg1);
      // We need to map some flags
      flags = marshal_o_flags_from_sim(arg2);
      // mode is a VAARG argument. Even so, those come through registers as well, just as regular arguments.
      mode = arg3;

      fflush(stdout);

      //printf("SIM OPEN: %s with flags: %x, local flags are: %x and mode 0%o\n", str1, arg2, flags, mode);
      ret_val = open(str1, flags, mode);
      //printf("SIM OPEN returned: %d, errno: %d\n", ret_val, errno);
      free(str1);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    }
    case SYS_close:
      if (arg1 > 2)
        ret_val = close(arg1);
      else
        ret_val = 0;
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    case SYS_read: {
      void *buffer = malloc(arg3);
      ret_val = read(arg1, buffer, arg3);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val >= 0)
        sim_core_write_buffer(sd, scpu, write_map, buffer, arg2, arg3);
      else
        SET_ERRNO(errno);
      free(buffer);
      break;
    }
    case SYS_write: {
      void *buffer = malloc(arg3);
      sim_core_read_buffer(sd, scpu, read_map, buffer, arg2, arg3);
      ret_val = write(arg1, buffer, arg3);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      free(buffer);
      break;
    }
    case SYS_lseek:
      ret_val = lseek(arg1, arg2, arg3);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    case SYS_unlink:
      str1 = sim_core_read_str(scpu, arg1);
      ret_val = unlink(str1);
      free(str1);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    case SYS_getpid:
      // Since we don't simulate multiple processes, we simply return the PID of the
      // simulator (unique across parallel runs, e.g. for temp file names);
      // user_mode_kill() takes it as the program itself.
      ret_val = getpid();
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      break;
    case SYS_kill: {
      int err = 0;
      ret_val = user_mode_kill(sd, scpu, (int32_t)arg1, (int32_t)arg2, &err);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(err);
      break;
    }
    case SYS_fstat: {
      // int fstat(int fd, struct stat *buf)
      struct stat statbuf;
      ret_val = fstat(arg1, &statbuf);
      if (ret_val == 0)
        {
          int err = sim_write_stat(sd, scpu, arg2, &statbuf);
          if (err != 0)
            {
              ret_val = -1;
              errno = err;
            }
        }
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    }

    // These are not implemented
    case SYS_argvlen:
    case SYS_argv:
      TRACE_EVENTS (scpu, "Unknown SYSCALL: %d", syscall_no);
      sim_engine_halt(sd, scpu, NULL, sim_pc_get(scpu), sim_stopped, SIM_SIGTRAP);
      break;
    case SYS_chdir:
      str1 = sim_core_read_str(scpu, arg1);
      ret_val = chdir(str1);
      free(str1);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    case SYS_stat: {
      // int stat(const char *path, struct stat *buf)
      struct stat statbuf;
      str1 = sim_core_read_str(scpu, arg1);
      ret_val = stat(str1, &statbuf);
      free(str1);
      if (ret_val == 0)
        {
          int err = sim_write_stat(sd, scpu, arg2, &statbuf);
          if (err != 0)
            {
              ret_val = -1;
              errno = err;
            }
        }
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    }
    case SYS_chmod:
      str1 = sim_core_read_str(scpu, arg1);
      ret_val = chmod(str1, arg2);
      free(str1);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    case SYS_utime: {
      // int utime(const char *path, const struct utimbuf *times); NULL
      // times means now.
      struct utimbuf times;
      str1 = sim_core_read_str(scpu, arg1);
      if (arg2 != 0)
        {
          times.actime = (time_t)(int64_t)sim_read_le(sd, scpu, arg2 + NEWLIB_UTIMBUF_ACTIME, NEWLIB_TIME_T_SIZE);
          times.modtime = (time_t)(int64_t)sim_read_le(sd, scpu, arg2 + NEWLIB_UTIMBUF_MODTIME, NEWLIB_TIME_T_SIZE);
        }
      ret_val = utime(str1, arg2 != 0 ? &times : NULL);
      free(str1);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    }
    case SYS_time: {
      // newlib's time_t is 64 bits: return it in $r4 (low) and $r5 (high).
      uint64_t now = (uint64_t)(int64_t)time(NULL);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)now, BREW_REG_TYPE_INT32);
      SIM_REG_T(BREW_REG_ARG1) = MAKE_INT((uint32_t)(now >> 32), BREW_REG_TYPE_INT32);
      if (arg1 != 0)
        sim_write_le(sd, scpu, arg1, now, NEWLIB_TIME_T_SIZE);
      break;
    }
    case SYS_gettimeofday: {
      // int gettimeofday(struct timeval *tv, void *tz)
      struct timeval time_val;
      ret_val = gettimeofday(&time_val, NULL);
      if (ret_val == 0 && arg1 != 0)
        {
          sim_write_le(sd, scpu, arg1 + NEWLIB_TIMEVAL_TV_SEC, (uint64_t)(int64_t)time_val.tv_sec, NEWLIB_TIME_T_SIZE);
          sim_write_le(sd, scpu, arg1 + NEWLIB_TIMEVAL_TV_USEC, (uint32_t)time_val.tv_usec, 4);
        }
      // The timezone argument is obsolete; report UTC like most systems do.
      if (ret_val == 0 && arg2 != 0)
        {
          sim_write_le(sd, scpu, arg2 + NEWLIB_TIMEZONE_MINUTESWEST, 0, 4);
          sim_write_le(sd, scpu, arg2 + NEWLIB_TIMEZONE_DSTTIME, 0, 4);
        }
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
    }
    case SYS_times: {
      // clock_t times(struct tms *buf). newlib's clock_t is 32 bits and
      // counts in CLOCKS_PER_SEC (1000) ticks per second; convert from the
      // host's clock tick rate. The times reported are the host's, i.e. the
      // simulator process's CPU time and the host's elapsed time.
      uint64_t now_ticks;
#if ! defined __MINGW32__
      struct tms time_buf;
      clock_t host_now = times(&time_buf);
      long host_hz = sysconf(_SC_CLK_TCK);
      if (host_now == (clock_t)-1 || host_hz <= 0)
        {
          uint32_t err = (uint32_t)(host_now == (clock_t)-1 ? errno : EINVAL);
          SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)-1, BREW_REG_TYPE_INT32);
          SET_ERRNO(err);
          break;
        }
#define TO_NEWLIB_TICKS(t) ((uint32_t)((uint64_t)(t) * NEWLIB_CLOCKS_PER_SEC / (uint64_t)host_hz))
      now_ticks = TO_NEWLIB_TICKS(host_now);
      if (arg1 != 0)
        {
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_UTIME, TO_NEWLIB_TICKS(time_buf.tms_utime), 4);
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_STIME, TO_NEWLIB_TICKS(time_buf.tms_stime), 4);
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_CUTIME, TO_NEWLIB_TICKS(time_buf.tms_cutime), 4);
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_CSTIME, TO_NEWLIB_TICKS(time_buf.tms_cstime), 4);
        }
#undef TO_NEWLIB_TICKS
#else // __MINGW32__
      // No times() on the host: report process time from clock().
      now_ticks = (uint64_t)clock() * NEWLIB_CLOCKS_PER_SEC / CLOCKS_PER_SEC;
      if (arg1 != 0)
        {
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_UTIME, (uint32_t)now_ticks, 4);
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_STIME, 0, 4);
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_CUTIME, 0, 4);
          sim_write_le(sd, scpu, arg1 + NEWLIB_TMS_CSTIME, 0, 4);
        }
#endif // __MINGW32__
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)now_ticks, BREW_REG_TYPE_INT32);
      break;
    }
#if ! defined __MINGW32__
    case SYS_link:
      str1 = sim_core_read_str(scpu, arg1);
      str2 = sim_core_read_str(scpu, arg2);
      ret_val = link(str1, str2);
      free(str1);
      free(str2);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == -1)
        SET_ERRNO(errno);
      break;
#endif // __MINGW32__

    // Program arguments (used by crt0 to build argv), as in sim/common/syscall.c.
    case SYS_argc:
      ret_val = countargv(STATE_PROG_ARGV(sd));
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      break;
    case SYS_argnlen:
      // int argnlen(int n): length of argument n, without the terminating NUL.
      if ((int32_t)arg1 >= 0 && (int32_t)arg1 < countargv(STATE_PROG_ARGV(sd)))
        ret_val = strlen(STATE_PROG_ARGV(sd)[arg1]);
      else
        {
          ret_val = -1;
          SET_ERRNO(EINVAL);
        }
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      break;
    case SYS_argn: {
      // char *argn(int n, char *buf): copies argument n, with its NUL, to buf.
      uint32_t result = (uint32_t)-1;
      if ((int32_t)arg1 >= 0 && (int32_t)arg1 < countargv(STATE_PROG_ARGV(sd)))
        {
          const char *arg = STATE_PROG_ARGV(sd)[arg1];
          size_t len = strlen(arg) + 1;
          if (sim_core_write_buffer(sd, scpu, write_map, arg, arg2, len) == len)
            result = arg2;
          else
            SET_ERRNO(EFAULT);
        }
      else
        SET_ERRNO(EINVAL);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT(result, BREW_REG_TYPE_INT32);
      break;
    }

    // These are not implemented
    case SYS_reconfig:
      TRACE_EVENTS (scpu, "Unknown SYSCALL: %d", syscall_no);
      sim_engine_halt(sd, scpu, NULL, sim_pc_get(scpu), sim_stopped, SIM_SIGTRAP);
      break;
    // Brew-specific calls:
    case BREW_isatty:
      ret_val = isatty(arg1);
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      if (ret_val == 0)
        SET_ERRNO(errno);
      break;

    case BREW_getentropy: {
      // int getentropy(void *buf, size_t len): fills buf with len random
      // bytes from the host. Unlike the host's, any length is accepted
      // (newlib's getentropy has no limit either); it is read in chunks of
      // at most 256 bytes, the host call's limit.
#if ! defined __MINGW32__
      uint8_t chunk[256];
      uint32_t done = 0;
      ret_val = 0;
      while (done < arg2)
        {
          uint32_t len = min(arg2 - done, (uint32_t)sizeof(chunk));
          if (getentropy(chunk, len) != 0)
            {
              ret_val = -1;
              SET_ERRNO(errno);
              break;
            }
          if (sim_core_write_buffer(sd, scpu, write_map, chunk, arg1 + done, len) != len)
            {
              ret_val = -1;
              SET_ERRNO(EFAULT);
              break;
            }
          done += len;
        }
#else // __MINGW32__
      ret_val = -1;
      SET_ERRNO(ENOSYS);
#endif // __MINGW32__
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      break;
    }

    case BREW_ioctl: {
      int fd = arg1;
      int cmd = arg2;
      uint32_t arg_ptr = arg3;
      // At this point we only support a tiny subset of the IOCTLs on the host
      switch (cmd) {
        case NEWLIB_TCSETS:
        case NEWLIB_TCSETSW:
        case NEWLIB_TCSETSF: {
          newlib_termios target_buffer;
          struct termios host_buffer;
          sim_core_read_buffer(sd, scpu, read_map, &target_buffer, arg_ptr, sizeof(target_buffer));
          host_buffer.c_iflag = target_buffer.c_iflag;
          host_buffer.c_oflag = target_buffer.c_oflag;
          host_buffer.c_cflag = target_buffer.c_cflag;
          host_buffer.c_lflag = target_buffer.c_lflag;
          host_buffer.c_line  = target_buffer.c_line;
          memcpy(host_buffer.c_cc, target_buffer.c_cc, min(sizeof(host_buffer.c_cc), sizeof(target_buffer.c_cc)));
          host_buffer.c_ispeed = target_buffer.c_ispeed;
          host_buffer.c_ospeed = target_buffer.c_ospeed;
          ret_val = ioctl(fd, cmd, &host_buffer);
          if (ret_val == -1)
            SET_ERRNO(errno);
        } break;
        case NEWLIB_TCGETS: {
          struct termios host_buffer;
          ret_val = ioctl(fd, cmd, &host_buffer);
          if (ret_val == -1) {
            SET_ERRNO(errno);
          } else {
            newlib_termios target_buffer;
            target_buffer.c_iflag = host_buffer.c_iflag;
            target_buffer.c_oflag = host_buffer.c_oflag;
            target_buffer.c_cflag = host_buffer.c_cflag;
            target_buffer.c_lflag = host_buffer.c_lflag;
            target_buffer.c_line  = host_buffer.c_line;
            memcpy(target_buffer.c_cc, host_buffer.c_cc, min(sizeof(host_buffer.c_cc), sizeof(target_buffer.c_cc)));
            target_buffer.c_ispeed = host_buffer.c_ispeed;
            target_buffer.c_ospeed = host_buffer.c_ospeed;
            sim_core_write_buffer(sd, scpu, write_map, &target_buffer, arg_ptr, sizeof(target_buffer));
          }
        } break;
        case NEWLIB_TIOCINQ: {
          int32_t val;
          ret_val = ioctl(fd, FIONREAD, &val);
          if (ret_val == -1) {
            SET_ERRNO(errno);
          } else {
            sim_core_write_buffer(sd, scpu, write_map, &val, arg_ptr, 4);
          }
        } break;
        default:
          ret_val = -1;
          SET_ERRNO(EINVAL);
        break;
      }

      // errno (if any) has already been set by the individual requests above.
      SIM_REG_T(BREW_REG_ARG0) = MAKE_INT((uint32_t)ret_val, BREW_REG_TYPE_INT32);
      break;
    }
    default:
      TRACE_EVENTS (scpu, "Unknown SYSCALL: %d", syscall_no);
      sim_engine_halt(sd, scpu, NULL, sim_pc_get(scpu), sim_stopped, SIM_SIGTRAP);
      break;
  }
}




static void check_alignment(sim_cpu *scpu, uint32_t addr, int length)
{
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  SIM_DESC sd = CPU_STATE(scpu);

  switch (length) {
    case 8:
    return;
    case 16:
      if ((addr & 1) != 0)
        {
          sim_state->ecause = BREW_EXCEPTION_UNALIGNED;
          sim_state->csr_eaddr = addr;
        }
    return;
    case 32:
      if ((addr & 3) != 0)
        {
          sim_state->ecause = BREW_EXCEPTION_UNALIGNED;
          sim_state->csr_eaddr = addr;
        }
    return;
  }
  SIM_ASSERT(false);
}


static INLINE void record_mem_trace(sim_cpu *scpu, uint32_t addr, int access_size, bool is_write, uint32_t value)
{
  BREW_SIM_CPU (scpu)->mem_trace.addr = addr;
  BREW_SIM_CPU (scpu)->mem_trace.is_write = is_write;
  BREW_SIM_CPU (scpu)->mem_trace.access_size = access_size;
  BREW_SIM_CPU (scpu)->mem_trace.value = value;
  BREW_SIM_CPU (scpu)->mem_trace.is_valid = true;
}

static INLINE void read_mem(sim_cpu *scpu, uint32_t vma, int length, uint32_t *value, v2p_addr_ftype v2p_addr)
{
  SIM_DESC sd = CPU_STATE(scpu);
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  uint32_t pma;

  check_alignment(scpu, vma, length);
  if (sim_state->ecause != BREW_EXCEPTION_NONE)
    return;

  v2p_addr(scpu, vma, acc_read, &pma);
  if (sim_state->ecause != BREW_EXCEPTION_NONE)
    return;

  switch (length) {
    case 8:  *value = sim_core_read_aligned_1(scpu, CPU_PC_GET(scpu), read_map, pma); break;
    case 16: *value = sim_core_read_aligned_2(scpu, CPU_PC_GET(scpu), read_map, pma); break;
    case 32: *value = sim_core_read_aligned_4(scpu, CPU_PC_GET(scpu), read_map, pma); break;
    default: SIM_ASSERT(false);
  }
  record_mem_trace(scpu, vma, length,  false, *value);
}

static INLINE uint32_t read_inst(sim_cpu *scpu, uint32_t vma, int length, v2p_addr_ftype v2p_addr)
{
  SIM_DESC sd = CPU_STATE(scpu);
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  uint32_t pma;
  uint32_t ret_val;

  // For instructions, we ignore the LSB --> this also means that there's no possibility for an unaligned exception
  vma &= ~1;

  v2p_addr(scpu, vma, acc_exec, &pma);
  if (sim_state->ecause != BREW_EXCEPTION_NONE)
    return 0;


  switch (length) {
    case 8:  ret_val = sim_core_read_aligned_1(scpu, CPU_PC_GET(scpu), exec_map, pma); break;
    case 16: ret_val = sim_core_read_aligned_2(scpu, CPU_PC_GET(scpu), exec_map, pma); break;
    case 32: ret_val = sim_core_read_unaligned_4(scpu, CPU_PC_GET(scpu), exec_map, pma); break;
    default: SIM_ASSERT(false);
  }
  record_mem_trace(scpu, vma, length,  false, ret_val);
  return ret_val;
}

static INLINE void write_mem(sim_cpu *scpu, uint32_t vma, int length, uint32_t value, v2p_addr_ftype v2p_addr)
{
  SIM_DESC sd = CPU_STATE(scpu);
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  uint32_t pma;

  check_alignment(scpu, vma, length);
  if (sim_state->ecause != BREW_EXCEPTION_NONE)
    return;

  v2p_addr(scpu, vma, acc_write, &pma);
  if (sim_state->ecause != BREW_EXCEPTION_NONE)
    return;

  record_mem_trace(scpu, vma, length, true, value);
  switch (length) {
    case 8:  sim_core_write_aligned_1(scpu, CPU_PC_GET(scpu), write_map, pma, value); return;
    case 16: sim_core_write_aligned_2(scpu, CPU_PC_GET(scpu), write_map, pma, value); return;
    case 32: sim_core_write_aligned_4(scpu, CPU_PC_GET(scpu), write_map, pma, value); return;
    default: SIM_ASSERT(false);
  }
}




static _Float16 brew_rsqrt_fp16(_Float16 num)
{
  return 1.0f / sqrtf(num);
}

static float brew_rsqrt(float num)
{
  return 1.0f / sqrtf(num);
}



/////////////////////////////////////////////////////////////////////////
// BREW MODEL
/////////////////////////////////////////////////////////////////////////

typedef struct brew_model_info
{
  /* Common to all models; currently empty. Model-specific info structs embed this as
     their first member.  */
  int unused;
} brew_model_info;

static void brew_model_done(sim_cpu *scpu)
{
  SIM_DESC sd = CPU_STATE(scpu);

  free(BREW_SIM_CPU (scpu)->model_info);
  if (STATE_VERBOSE_P(sd))
    sim_io_printf(sd, "Done with model BREW\n");
}

// The I/O devices of the Anachron FPGA system (see the address map above).
// See espresso_model_setup_sim for how sim_hw_parse paths work.
static void attach_anachron_devices(SIM_DESC sd)
{
  struct brew_sim_cpu *cpu0 = BREW_SIM_CPU (STATE_CPU(sd, 0)); // the options are stored on the first CPU

  sim_hw_parse(sd, "/core/brew_con@%#x/reg %#x %i",                  cpu0->console_base,     cpu0->console_base,     ANACHRON_UART_SIZE);
  sim_hw_parse(sd, "/core/brew_gpio@%#x/reg %#x %i",                 ANACHRON_GPIO_INT_BASE, ANACHRON_GPIO_INT_BASE, ANACHRON_GPIO_INT_SIZE);
  sim_hw_parse(sd, "/core/brew_gpio@%#x:print_on_write/reg %#x %i",  ANACHRON_GPIO_3_BASE,   ANACHRON_GPIO_3_BASE,   ANACHRON_GPIO_3_SIZE);
  sim_hw_parse(sd, "/core/brew_simctl@%#x/reg %#x %i",               cpu0->simctl_base,      cpu0->simctl_base,      BREW_SIMCTL_SIZE);
}

static void brew_model_setup_sim(SIM_DESC sd, sim_cpu *scpu)
{
  // Flat main memory for program storage, 0 to 2GB.
  if (STATE_ENVIRONMENT(sd) == OPERATING_ENVIRONMENT)
    {
      // Bare-metal programs also get the Anachron devices. They overlay main
      // memory: memory is attached at level 1, so the devices (level 0) take
      // precedence where they overlap it. User-environment programs don't get
      // them, because a program with more than ~124kB of text (it starts at
      // 0x1000) would run into the console at 0x20000.
      sim_do_command(sd, " memory region 0x00000000@1,0x80000000");
      attach_anachron_devices(sd);
    }
  else
    sim_do_command(sd, " memory region 0x00000000,0x80000000");
}

static void brew_model_setup_sd(SIM_DESC sd ATTRIBUTE_UNUSED)
{
  sim_cpu *scpu = STATE_CPU(sd, 0); // It's a hack, but the ROM FW is always stored on the model_info structure of the first CPU

  const char *rom_fw = BREW_SIM_CPU (scpu)->rom_file_name;
  if (rom_fw != NULL)
    {
      sim_io_eprintf(sd, "WARNING: rom-file %s ignored for brew models\n", rom_fw);
    }
}

static void brew_model_v2p_addr(sim_cpu *scpu, uint32_t v_addr, brew_access_modes access_mode, uint32_t *p_addr)
{
  SIM_DESC sd = CPU_STATE(scpu);

  SIM_ASSERT(p_addr != NULL);
  *p_addr = v_addr;
}

static void brew_model_read_mem(sim_cpu *scpu, uint32_t vma, int length, uint32_t *value)
{
  read_mem(scpu, vma, length, value, brew_model_v2p_addr);
}

static uint32_t brew_model_read_inst(sim_cpu *scpu, uint32_t vma, int length)
{
  return read_inst(scpu, vma, length, brew_model_v2p_addr);
}

static void brew_model_write_mem(sim_cpu *scpu, uint32_t vma, int length, uint32_t value)
{
  write_mem(scpu, vma, length, value, brew_model_v2p_addr);
}

static void brew_model_write_csr(sim_cpu *scpu, uint16_t addr, uint32_t data)
{
  SIM_DESC sd = CPU_STATE(scpu);
  sim_engine_abort(sd, scpu, NULL_CIA, "Unknown write at CSR address 0x%04x", addr);
}

static uint32_t brew_model_read_csr(sim_cpu *scpu, uint16_t addr)
{
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  SIM_DESC sd = CPU_STATE(scpu);
  if (sim_state->is_task_mode) addr |= 0x8000;
  switch (addr) {
    case BREW_CSR_MARCH:
      return 0;
    break;
    case BREW_CSR_CAPABILITY:
      // FP_SUPPORT (bit 0) is clear: the toolchain only supports the type-less variant.
      return (sim_state->no_multiply ? 0 : BREW_CAPABILITY_MUL_SUPPORT)
             | (sim_state->no_shift ? 0 : BREW_CAPABILITY_SHIFT_SUPPORT);
    break;
    case BREW_CSR_FPSTAT:
      sim_engine_abort(sd, scpu, NULL_CIA, "FIXME: brew model doesn't support CSR read of FPSTAT");
    break;
    case BREW_CSR_ECAUSE: {
      uint32_t ret_val = sim_state->csr_ecause;
      sim_state->csr_ecause = BREW_EXCEPTION_NONE;
      return ret_val;
    } break;
    case BREW_CSR_EADDR:
      return sim_state->csr_eaddr;
    break;
    default:
      sim_engine_abort(sd, scpu, NULL_CIA, "Unknown read at CSR address 0x%04x", addr);
    break;
  }
}

static void brew_model_handle_exception(sim_cpu *scpu)
{
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  SIM_DESC sd = CPU_STATE(scpu);
  // TODO: don't forget to set ntpc, nspc, nis_task_mode as appropriate
  if (!sim_state->is_task_mode)
    {
      // An exception in SCHEDULER mode is almost always a bug in the program,
      // so the simulation stops there. With --scheduler-exceptions=reset (the
      // operating environment only) execution restarts at address 0 in
      // SCHEDULER mode as on the hardware: like a reset, but keeping the CSRs
      // (csr_ecause tells the two apart).
      if (BREW_SIM_CPU (STATE_CPU(sd, 0))->scheduler_exc_reset
          && STATE_ENVIRONMENT(sd) == OPERATING_ENVIRONMENT)
        {
          sim_state->nspc = 0;
          sim_state->nis_task_mode = false;
          return;
        }
      sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGTRAP);
    }
  switch (STATE_ENVIRONMENT(sd))
    {
    case USER_ENVIRONMENT:
    case VIRTUAL_ENVIRONMENT:
      // All but the SYSCALL exception are fatal in user-mode sim
      switch(sim_state->ecause)
        {
        case BREW_EXCEPTION_HWI:               sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_FILL:              sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_BREAK:             sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGTRAP); break;
        case BREW_EXCEPTION_SYSCALL:           user_mode_handle_syscall(sd, scpu); break;
        case BREW_EXCEPTION_SWI_3:             sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_SWI_4:             sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_SWI_5:             sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_SWI_6:             sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_SWI_7:             sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_UNKNOWN_INST:      sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_TYPE:              sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGILL); break;
        case BREW_EXCEPTION_UNALIGNED:         sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGSEGV); break;
        default:                               sim_engine_halt(sd, scpu, NULL, sim_state->tpc, sim_stopped, SIM_SIGNONE); break;
        }
      break;
    case OPERATING_ENVIRONMENT:
      // In system mode simulations, we simply switch to scheduler mode
      sim_state->nis_task_mode = false;
      break;
    default:
      SIM_ASSERT(false);
    }
}

static bool brew_model_handle_interrupt(sim_cpu *scpu)
{
  BREW_SIM_CPU (scpu)->sim_state.woi = false;   // no interrupts: woi does nothing
  return false;
}

static void brew_model_reset_cpu(sim_cpu *scpu, bool is_user_mode_sim)
{
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;

  sim_state->dirty_map = 0;
  sim_state->spc = 0;
  sim_state->tpc = 0;
  sim_state->reg[BREW_REG_SP] = MAKE_INT(0x01000000, BREW_REG_TYPE_INT32); // Setting $sp to something meaningful
  sim_state->is_task_mode = is_user_mode_sim;
  sim_state->ll_valid = false;
  /* FIXME: do we want to get some other state in the registers? */
  /* Such as:
     - explicit randomization
     - results of POST
     - version/revision info
  */
}

void brew_model_init(sim_cpu *scpu)
{
  SIM_DESC sd = CPU_STATE(scpu);

  // sd is NULL when the model comes from --model: sim_parse_args runs before
  // sim_post_argv_init links the CPUs to their state.
  if (sd != NULL && STATE_VERBOSE_P(sd))
    sim_io_printf(sd, "Setting model to BREW\n");

  BREW_SIM_CPU (scpu)->model_info = ZALLOC(brew_model_info);
  struct brew_model_functions *model_functions = &BREW_SIM_CPU (scpu)->sim_state.model_functions;
  model_functions->setup_sim = brew_model_setup_sim;
  model_functions->setup_sd = brew_model_setup_sd;
  model_functions->free_model_info = brew_model_done;
  model_functions->read_mem = brew_model_read_mem;
  model_functions->read_inst = brew_model_read_inst;
  model_functions->write_mem = brew_model_write_mem;
  model_functions->write_csr = brew_model_write_csr;
  model_functions->read_csr = brew_model_read_csr;
  model_functions->handle_exception = brew_model_handle_exception;
  model_functions->reset_cpu = brew_model_reset_cpu;
  model_functions->handle_interrupt = brew_model_handle_interrupt;
  model_functions->rsqrt_fp16 = brew_rsqrt_fp16;
  model_functions->rsqrt = brew_rsqrt;

  // Set up the simulator for this CPU (sim_model_set calls us once per CPU).
  // That needs 'sd', which is only populated if the model is the default one
  // (set in sim_post_argv_init). If the model is specified on the command line,
  // sim_open in interp.c calls setup_sim after sim_config instead.
  if (sd != NULL)
    model_functions->setup_sim(sd, scpu);
}



/////////////////////////////////////////////////////////////////////////
// ESPRESSO MODEL
/////////////////////////////////////////////////////////////////////////

static const uint32_t ESPRESSO_ROM_BASE        = 0x00000000;
static const uint32_t ESPRESSO_ROM_SIZE        = 64*1024;
static const uint32_t ESPRESSO_ROM_DECODE_SIZE = 0x00010000;
static const uint32_t ESPRESSO_RAM_BASE        = 0x08000000;
static const uint32_t ESPRESSO_RAM_SIZE        = 1*1024*1024;
static const uint32_t ESPRESSO_RAM_DECODE_SIZE = 0x04000000;

typedef struct espresso_model_info {
  brew_model_info base; /* must be first */
  uint32_t pmem_base;
  uint32_t pmem_limit;
  uint32_t dmem_base;
  uint32_t dmem_limit;
  uint32_t bus_if_cfg;
  uint32_t spltbus_cfg;
  // DMA controller: no peripheral ever requests a transfer in the simulation,
  // so an active channel stays active and no channel interrupt is ever raised.
  uint32_t dma_addr[4];
  uint32_t dma_limit[4];
  uint32_t dma_config[4];
  bool dma_active[4];
  uint32_t dma_int_stat;
  // Timer (timer.py), in core cycles (sim_state.time): the count is 0 in cycle
  // timer_start and reaches the limit every limit + 1 cycles; reaching it while
  // enabled sets the pending bit from the next cycle. Ticks before cycle
  // timer_checked are accounted for. CSR writes take effect in the cycle after
  // the writing instruction retired, which is known only at the next
  // instruction boundary (with the cycle model, the instruction is timed after
  // it executed), so they wait in timer_w_* until then (espresso_timer_commit).
  uint32_t timer_limit;
  uint64_t timer_start;
  uint64_t timer_checked;
  bool timer_enabled;
  bool timer_pending;
  bool timer_w_limit, timer_w_ctrl, timer_w_clear;
  uint32_t timer_w_limit_val;
  bool timer_w_ctrl_val;
  char *rom_buffer;
  char *ram_buffer;
  char *rom_fw_name;
} espresso_model_info;

static void espresso_model_done(sim_cpu *scpu)
{
  SIM_DESC sd = CPU_STATE(scpu);
  uint32_t wait_state;

  if (STATE_VERBOSE_P(sd))
    sim_io_printf(sd, "Done with model ESPRESSO\n");
  SIM_ASSERT(BREW_SIM_CPU (scpu)->model_info != NULL);
  espresso_model_info *model_info = (espresso_model_info*)BREW_SIM_CPU (scpu)->model_info;

  // detach the ROM and RAM memories to all aliased locations.
  if (model_info->rom_buffer != NULL) {
    for (wait_state=0;wait_state<=15;++wait_state) {
      uint32_t rom_base = ESPRESSO_ROM_BASE + (wait_state << 28);
      sim_core_detach(
        sd,
        NULL,
        0,
        0, // address_space: not sure what this is
        rom_base
      );
    }
    free(model_info->rom_buffer);
    model_info->rom_buffer = NULL;
  }

  if (model_info->ram_buffer != NULL) {
    for (wait_state=0;wait_state<=15;++wait_state) {
      uint32_t ram_base = ESPRESSO_RAM_BASE + (wait_state << 28);
      sim_core_detach(
        sd,
        NULL,
        0,
        0, // address_space: not sure what this is
        ram_base
      );
    }
    free(model_info->ram_buffer);
    model_info->ram_buffer = NULL;
  }

  if (model_info->rom_fw_name != NULL) {
    free(model_info->rom_fw_name);
    model_info->rom_fw_name = NULL;
  }

  free(BREW_SIM_CPU (scpu)->model_info);
  BREW_SIM_CPU (scpu)->model_info = NULL;
}

// Returns a 64-bit aligned buffer.
static char* align_alloc(size_t size)
{
  size_t alloc_size = ((size + 7) / 8) * 8;
  return (char*)zalloc(alloc_size);
}

static void espresso_model_setup_sim(SIM_DESC sd, sim_cpu *scpu)
{
  int32_t wait_state;
  espresso_model_info *model_info = (espresso_model_info*)BREW_SIM_CPU (scpu)->model_info;

  //char buf[256];
  //snprintf(buf, sizeof(buf), " memory region 0x%08x,0x%08x", ESPRESSO_ROM_BASE, ESPRESSO_ROM_SIZE);
  //sim_do_command(sd, buf);
  //snprintf(buf, sizeof(buf), " memory region 0x%08x,0x%08x", ESPRESSO_RAM_BASE, ESPRESSO_RAM_SIZE);
  //sim_do_command(sd, buf);

  // Attach the ROM and RAM memories to all aliased locations.
  model_info->rom_buffer = align_alloc(ESPRESSO_ROM_SIZE);
  for (wait_state=0;wait_state<=15;++wait_state) {
    uint32_t rom_base = ESPRESSO_ROM_BASE + (wait_state << 28);
    sim_core_attach(
      sd,
      NULL,
      0,
      access_read_write_exec, // For now, allow writes into ROM as well. Maybe later change to read-only???
      0, // address_space: not sure what this is
      rom_base,
      ESPRESSO_ROM_DECODE_SIZE,
      ESPRESSO_ROM_SIZE,
      NULL, // client HW (struct hw *)
      model_info->rom_buffer // buffer
    );
  }

  model_info->ram_buffer = align_alloc(ESPRESSO_RAM_SIZE);
  for (wait_state=0;wait_state<=15;++wait_state) {
    uint32_t ram_base = ESPRESSO_RAM_BASE + (wait_state << 28);
    sim_core_attach(
      sd,
      NULL,
      0,
      access_read_write_exec,
      0, // address_space: not sure what this is
      ram_base,
      ESPRESSO_RAM_DECODE_SIZE,
      ESPRESSO_RAM_SIZE,
      NULL, // client HW (struct hw *)
      model_info->ram_buffer // buffer
    );
  }

  /*
  This is very poorly documented, but here's what I gathered so far:

  Devices participate in a hierarchy, normally starting from 'core'. The last entry in the path is usually a 'reg' entry, which
  lists the base/length pairs of the register entries that are assigned to the device.

  The device creation actually happens as the core walks the path, so really what's going on is that the device gets created because
  there is a 'reg' entry for it.

  At any rate, the reg entry gets stored in the 'hw' structure for the device. The number of base/size pairs is only implicitly stored,
  the device needs to know how many to expect (although the corresponding query function `hw_find_reg_array_property` errs out with
  return code 0 if an incorrect index is used, so in theory the detection of the number of entries could be made dynamic).

  The actual registration of these addresses is the responsibility of the device; it is not done automatically.

  Register addresses are also going through address translation in the hierarchy, something I don't use (thus understand) completely
  at the moment.

  Since device creation happens during the walk of the path, multiple instances of devices is not trivial to create.

  One mechanism is to provide a different name then the family. The family is provided in parenthesis. So,
     /core/foo/reg
  creates a foo sub-device with name='foo' and family='foo' as well.
     /core/(foo)bar/reg
  creates a foo sub-device with name='bar' and family='foo'.

  It is the 'family' that determines what device model gets used, and this needs to be one of the recognized names (dv-...).
  The name can be whatever. Also, if family is provided explicitly, it must precede the name. So `(foo)bar` is valid,
  while `bar(foo)` is not.

  There are other options that can be specified in the path to a device:

  /core/foo@unit/reg: would create a 'unit'. This will simply get passed to a callback on the 'bus' device's to_unit_decode.
    This is normally set to 'generic_hw_unit_decode'. The normal use is to create different instances of the same device
    at different base-addresses, which is what I'm using it for as well.

  /core/foo:args/reg: would create 'arguments': Whatever follows gets copied into hw->args_of_hw as a string, which then can
    be accessed through the 'hw_args' macro. I'm using it to pass an argument to the GPIO model, such that when it is written,
    it prints the value as a character. This is in accordance with the RTL simulator.

  Apart from register space definitions, one could also make 'port connections'. These (I think) are useful for interrupt
  or DMA routing. It takes the form: "/core/source_dev > rx   src_rx   /core/target_dev"

  */
  attach_anachron_devices(sd);
}

// This is a routine that loads an binary into memory without modifying the bfd-related structures in 'sd'
// It is based on sim_load and sim_analyze_program, but gutted to keep state local
static SIM_RC load_binary(SIM_DESC sd, const char *prog_name)
{
  bfd *prog_bfd;

  SIM_ASSERT(STATE_MAGIC (sd) == SIM_MAGIC_NUMBER);

  prog_bfd = sim_load_file(
    sd,
    STATE_MY_NAME(sd),                       // Name to print in error messages
    STATE_CALLBACK(sd),                      // stream writer for error messages
    prog_name,                               // name of the program to load
    NULL,                                    // existing BFD if already opened
    STATE_OPEN_KIND(sd) == SIM_OPEN_DEBUG,   // whether to do verbose tracing
    STATE_LOAD_AT_LMA_P(sd),                 // whether to load to LMA or VMA address
    sim_write                                // callback to actually write sections to memory
  );
  if (prog_bfd == NULL)
    return SIM_RC_FAIL;
  bfd_close(prog_bfd);

  return SIM_RC_OK;
}

static void espresso_model_setup_sd(SIM_DESC sd)
{
  sim_cpu *scpu = STATE_CPU(sd, 0); // It's a hack, but the ROM FW is always stored on the model_info structure of the first CPU

  // Try to load ROM firmware
  const char *rom_fw = BREW_SIM_CPU (scpu)->rom_file_name;
  if (rom_fw != NULL)
    {
      if (load_binary(sd, rom_fw) != SIM_RC_OK)
        {
          sim_io_eprintf(sd, "WARNING: can't load ROM firmware from file %s\n", rom_fw);
        }
    }
}



static void espresso_model_v2p_addr(sim_cpu *scpu, uint32_t v_addr, brew_access_modes access_mode, uint32_t *p_addr)
{
  SIM_DESC sd = CPU_STATE(scpu);

  SIM_ASSERT(p_addr != NULL);

  espresso_model_info *model_info = (espresso_model_info *)(BREW_SIM_CPU (scpu)->model_info);

  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  // mask out wait-state (we don't care during simulation)
  const uint32_t ADDR_MASK = 0x0fffffff;
  if (!sim_state->is_task_mode) {
    *p_addr = v_addr & ADDR_MASK;
    return;
  }
  uint32_t base = model_info->dmem_base;
  uint32_t limit = model_info->dmem_limit;
  brew_exception_type exc = ESPRESSO_EXCEPTION_MEM_AV;
  if (access_mode == acc_exec) {
    base = model_info->pmem_base;
    limit = model_info->pmem_limit;
    exc = ESPRESSO_EXCEPTION_INST_AV;
  }
  if ((v_addr & ADDR_MASK & ~1023) > (limit & ADDR_MASK & ~1023)) {
    sim_state->ecause = exc;
    sim_state->csr_eaddr = v_addr;
    return;
  }
  *p_addr = ((v_addr & ADDR_MASK) + (base & ADDR_MASK & ~1023)) & ADDR_MASK;
}

static uint32_t espresso_model_read_inst(sim_cpu *scpu, uint32_t vma, int length);

bool brew_model_has_espresso_map(sim_cpu *scpu)
{
  return BREW_SIM_CPU (scpu)->sim_state.model_functions.read_inst == espresso_model_read_inst;
}

// Reads an instruction word without side effects (0 if it can't be fetched).
uint16_t brew_timing_read_insn_word(void *cpu, uint32_t vaddr)
{
  sim_cpu *scpu = cpu;
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  uint32_t paddr = vaddr & ~1;
  uint8_t buf[2];

  if (brew_model_has_espresso_map(scpu))
    {
      // The translation reports access violations in the CPU state: keep those intact.
      brew_exception_type ecause = sim_state->ecause;
      uint32_t eaddr = sim_state->csr_eaddr;
      bool av;

      espresso_model_v2p_addr(scpu, vaddr & ~1, acc_exec, &paddr);
      av = sim_state->ecause != ecause;
      sim_state->ecause = ecause;
      sim_state->csr_eaddr = eaddr;
      if (av)
        return 0;
    }
  if (sim_core_read_buffer(CPU_STATE(scpu), scpu, exec_map, buf, paddr, 2) != 2)
    return 0;
  return buf[0] | (buf[1] << 8);
}

// What the cycle model (--timing=espresso) needs of the system model: the
// TASK-mode translation bases, the fetch limit and bus_if_cfg_reg (the brew
// model has none of them: no translation or protection, the reset value).
void brew_timing_model_state(sim_cpu *scpu, uint32_t *pmem_base, uint32_t *dmem_base, uint32_t *pmem_limit,
                             uint32_t *bus_cfg)
{
  if (brew_model_has_espresso_map(scpu))
    {
      espresso_model_info *mi = (espresso_model_info *)(BREW_SIM_CPU (scpu)->model_info);
      *pmem_base = mi->pmem_base;
      *dmem_base = mi->dmem_base;
      *pmem_limit = mi->pmem_limit;
      *bus_cfg = mi->bus_if_cfg;
    }
  else
    {
      *pmem_base = 0;
      *dmem_base = 0;
      *pmem_limit = 0x0ffffc00;
      *bus_cfg = 0x80;
    }
}

static void espresso_model_read_mem(sim_cpu *scpu, uint32_t vma, int length, uint32_t *value)
{
  read_mem(scpu, vma, length, value, espresso_model_v2p_addr);
}

static uint32_t espresso_model_read_inst(sim_cpu *scpu, uint32_t vma, int length)
{
  return read_inst(scpu, vma, length, espresso_model_v2p_addr);
}

static void espresso_model_write_mem(sim_cpu *scpu, uint32_t vma, int length, uint32_t value)
{
  write_mem(scpu, vma, length, value, espresso_model_v2p_addr);
}


// The first cycle >= FROM in which the count equals the limit.
static uint64_t espresso_timer_next_reach(espresso_model_info *mi, uint64_t from)
{
  uint64_t period = (uint64_t)mi->timer_limit + 1;
  uint64_t first = mi->timer_start + mi->timer_limit;

  if (from <= first)
    return first;
  return first + (from - first + period - 1) / period * period;
}

// Accounts for the ticks before cycle NOW: the pending bit as in cycle NOW.
static void espresso_timer_update(espresso_model_info *mi, uint64_t now)
{
  if (now <= mi->timer_checked)
    return;
  if (mi->timer_enabled && espresso_timer_next_reach(mi, mi->timer_checked) < now)
    mi->timer_pending = true;
  mi->timer_checked = now;
}

// Applies the timer CSR writes of the instruction that retired in cycle
// sim_state.time (W): they take effect in W + 1 (a tick in W still counts,
// and beats a clear of the pending bit).
static void espresso_timer_commit(sim_cpu *scpu, espresso_model_info *mi)
{
  uint64_t w = BREW_SIM_CPU (scpu)->sim_state.time;
  bool tick_w;

  if (!mi->timer_w_limit && !mi->timer_w_ctrl && !mi->timer_w_clear)
    return;
  espresso_timer_update(mi, w);
  tick_w = mi->timer_enabled && espresso_timer_next_reach(mi, w) == w;
  if (mi->timer_w_clear)
    mi->timer_pending = tick_w;
  else if (tick_w)
    mi->timer_pending = true;
  if (mi->timer_checked < w + 1)
    mi->timer_checked = w + 1;
  if (mi->timer_w_ctrl)
    mi->timer_enabled = mi->timer_w_ctrl_val;
  if (mi->timer_w_limit)
    {
      mi->timer_limit = mi->timer_w_limit_val;
      mi->timer_start = w + 1;
    }
  mi->timer_w_limit = mi->timer_w_ctrl = mi->timer_w_clear = false;
}

// The cycle an instruction executing now does (the one after the last retirement).
static uint64_t espresso_now(sim_cpu *scpu)
{
  return BREW_SIM_CPU (scpu)->sim_state.time + 1;
}

static uint32_t espresso_timer_count(espresso_model_info *mi, uint64_t now)
{
  if (now < mi->timer_start)
    return 0;
  return (uint32_t)((now - mi->timer_start) % ((uint64_t)mi->timer_limit + 1));
}

// The first cycle >= CYCLE in which an interrupt is requested (for a woi
// waiting from CYCLE on); CYCLE itself if none can come (the functional
// model then stops at the woi).
static uint64_t espresso_wake_cycle(sim_cpu *scpu, uint64_t cycle)
{
  espresso_model_info *mi = (espresso_model_info *)(BREW_SIM_CPU (scpu)->model_info);

  espresso_timer_commit(scpu, mi);
  espresso_timer_update(mi, cycle);
  if (mi->timer_pending || mi->dma_int_stat != 0 || !mi->timer_enabled)
    return cycle;
  return espresso_timer_next_reach(mi, mi->timer_checked) + 1;
}

uint64_t brew_timing_wake_cycle(void *cpu, uint64_t cycle)
{
  sim_cpu *scpu = cpu;

  if (!brew_model_has_espresso_map(scpu))
    return cycle;
  return espresso_wake_cycle(scpu, cycle);
}

// The CSRs reachable at ADDR in the current mode: in TASK mode an access to x
// goes to x | 0x8000, so only the 0x8000 page is reachable.
static uint16_t espresso_csr_addr(sim_cpu *scpu, uint16_t addr)
{
  return BREW_SIM_CPU (scpu)->sim_state.is_task_mode ? (addr | 0x8000) : addr;
}

static void espresso_model_write_csr(sim_cpu *scpu, uint16_t addr, uint32_t data)
{
  espresso_model_info *mi = (espresso_model_info *)(BREW_SIM_CPU (scpu)->model_info);

  addr = espresso_csr_addr(scpu, addr);
  if (addr >= ESPRESSO_CSR_DMA_BASE && addr < ESPRESSO_CSR_DMA_BASE + 4 * ESPRESSO_DMA_CHANNELS)
    {
      int ch = (addr - ESPRESSO_CSR_DMA_BASE) / 4;
      switch ((addr - ESPRESSO_CSR_DMA_BASE) % 4)
        {
        case 0: mi->dma_addr[ch] = data; mi->dma_active[ch] = true; break;   // activates the channel
        case 1: mi->dma_limit[ch] = data; break;
        case 2: mi->dma_config[ch] = data & ESPRESSO_DMA_CONFIG_MASK; mi->dma_active[ch] = false; break;
        default: break;                                                     // status: read-only
        }
      return;
    }
  switch (addr) {
    case ESPRESSO_CSR_PMEM_BASE_REG:  mi->pmem_base  = data & (0x0fffffff) & ~1023; break;
    case ESPRESSO_CSR_PMEM_LIMIT_REG: mi->pmem_limit = data & (0x0fffffff) & ~1023; break;
    case ESPRESSO_CSR_DMEM_BASE_REG:  mi->dmem_base  = data & (0x0fffffff) & ~1023; break;
    case ESPRESSO_CSR_DMEM_LIMIT_REG: mi->dmem_limit = data & (0x0fffffff) & ~1023; break;
    case ESPRESSO_CSR_BUS_IF_CFG_REG: mi->bus_if_cfg = data & ESPRESSO_BUS_IF_CFG_MASK; break;
    case ESPRESSO_CSR_DMA_INT_STAT:   mi->dma_int_stat &= ~data; break;
    case ESPRESSO_CSR_TIMER_VAL_LIMIT:   // restarts the count
      mi->timer_w_limit = true;
      mi->timer_w_limit_val = data;
      break;
    case ESPRESSO_CSR_TIMER_INT_STATUS:  // W1C
      if (data & 1)
        mi->timer_w_clear = true;
      break;
    case ESPRESSO_CSR_TIMER_CTRL:
      mi->timer_w_ctrl = true;
      mi->timer_w_ctrl_val = data & 1;
      break;
    case ESPRESSO_CSR_SPLTBUS_CFG:    mi->spltbus_cfg = data; break;
    default: break;   // unused addresses (and the read-only ones) ignore writes
  }
}

static uint32_t espresso_model_read_csr(sim_cpu *scpu, uint16_t addr)
{
  espresso_model_info *mi = (espresso_model_info *)(BREW_SIM_CPU (scpu)->model_info);

  addr = espresso_csr_addr(scpu, addr);
  if (addr >= ESPRESSO_CSR_DMA_BASE && addr < ESPRESSO_CSR_DMA_BASE + 4 * ESPRESSO_DMA_CHANNELS)
    {
      int ch = (addr - ESPRESSO_CSR_DMA_BASE) / 4;
      switch ((addr - ESPRESSO_CSR_DMA_BASE) % 4)
        {
        case 0: return mi->dma_addr[ch];
        case 1: return mi->dma_limit[ch];
        case 2: return mi->dma_config[ch];
        default:  // bit 0 active, 1 request pending (never: no peripheral), 2 interrupt pending
          return (mi->dma_active[ch] ? 1 : 0) | (((mi->dma_int_stat >> ch) & 1) << 2);
        }
    }
  switch (addr) {
    case BREW_CSR_ECAUSE:
    case BREW_CSR_EADDR:
    case BREW_CSR_MARCH:
    case BREW_CSR_CAPABILITY:         return brew_model_read_csr(scpu, addr);
    case ESPRESSO_CSR_PMEM_BASE_REG:  return mi->pmem_base;
    case ESPRESSO_CSR_PMEM_LIMIT_REG: return mi->pmem_limit;
    case ESPRESSO_CSR_DMEM_BASE_REG:  return mi->dmem_base;
    case ESPRESSO_CSR_DMEM_LIMIT_REG: return mi->dmem_limit;
    case ESPRESSO_CSR_BUS_IF_CFG_REG: return mi->bus_if_cfg;
    case ESPRESSO_CSR_DMA_INT_STAT:   return mi->dma_int_stat;
    case ESPRESSO_CSR_TIMER_VAL_LIMIT: return espresso_timer_count(mi, espresso_now(scpu));
    case ESPRESSO_CSR_TIMER_INT_STATUS: espresso_timer_update(mi, espresso_now(scpu)); return mi->timer_pending ? 1 : 0;
    case ESPRESSO_CSR_TIMER_CTRL:     return mi->timer_enabled ? 1 : 0;
    case ESPRESSO_CSR_SPLTBUS_CFG:    return mi->spltbus_cfg;
    default:                          return 0;   // unused addresses read 0
  }
}

static void espresso_model_reset_cpu(sim_cpu *scpu, bool is_user_mode_sim)
{
  espresso_model_info *model_info = (espresso_model_info *)(BREW_SIM_CPU (scpu)->model_info);
  int ch;

  brew_model_reset_cpu(scpu, is_user_mode_sim);

  model_info->pmem_base = 0;
  model_info->dmem_base = 0;
  model_info->bus_if_cfg = 0x80;
  model_info->spltbus_cfg = 0;
  for (ch = 0; ch < 4; ++ch)
    {
      model_info->dma_addr[ch] = 0;
      model_info->dma_limit[ch] = 0;
      model_info->dma_config[ch] = 0;
      model_info->dma_active[ch] = false;
    }
  model_info->dma_int_stat = 0;
  model_info->timer_limit = 0;
  model_info->timer_start = 0;
  model_info->timer_checked = 0;
  model_info->timer_enabled = false;
  model_info->timer_pending = false;
  model_info->timer_w_limit = model_info->timer_w_ctrl = model_info->timer_w_clear = false;
  if (is_user_mode_sim)
    {
      // Setting $sp and limit registers to a minimally useful environment
      model_info->pmem_limit = 0x0ffffc00;
      model_info->dmem_limit = 0x0ffffc00;
      BREW_SIM_CPU (scpu)->sim_state.reg[BREW_REG_SP] = MAKE_INT(ESPRESSO_RAM_BASE + ESPRESSO_RAM_SIZE, BREW_REG_TYPE_INT32);
    }
  else
    {
      model_info->pmem_limit = 0;
      model_info->dmem_limit = 0;
    }
}

// Before each instruction: woi, then interrupts. The interrupt request is the
// timer's pending bit (the DMA controller never raises one here, and nothing
// drives n_int). In TASK mode it is taken in place of the instruction as
// exc_hwi; in SCHEDULER mode it only sets csr_ecause, for polling.
static bool espresso_model_handle_interrupt(sim_cpu *scpu)
{
  brew_sim_state *sim_state = &BREW_SIM_CPU (scpu)->sim_state;
  espresso_model_info *mi = (espresso_model_info *)(BREW_SIM_CPU (scpu)->model_info);
  bool int_req;

  espresso_timer_commit(scpu, mi);
  espresso_timer_update(mi, espresso_now(scpu));
  int_req = mi->timer_pending || mi->dma_int_stat != 0;
  if (sim_state->woi)
    {
      // The woi completes when an interrupt is requested (with the cycle
      // model, it already waited for it there): skip to the timer reaching
      // its limit, the only source that can raise one.
      sim_state->woi = false;
      if (!int_req)
        {
          uint64_t now = espresso_now(scpu);
          uint64_t then = espresso_wake_cycle(scpu, now);

          if (then == now)
            {
              SIM_DESC sd = CPU_STATE(scpu);
              sim_io_eprintf(sd, "woi: no interrupt can arrive (timer interrupt disabled); stopping\n");
              sim_engine_halt(sd, scpu, NULL, sim_state->is_task_mode ? sim_state->tpc : sim_state->spc,
                              sim_stopped, SIM_SIGTRAP);
            }
          sim_state->time_skew += then - now;   // the cycle model's clock doesn't see this wait
          sim_state->time = then - 1;
          espresso_timer_update(mi, then);
          int_req = mi->timer_pending;
        }
    }
  // In TASK mode, an interrupt requested before the next instruction leaves
  // decode (int_horizon, from the cycle model; else the next cycle) is taken
  // in its place, in the cycle it is requested.
  sim_state->int_cycle = espresso_now(scpu);
  if (!int_req && sim_state->is_task_mode && sim_state->int_horizon > espresso_now(scpu))
    {
      uint64_t wake = espresso_wake_cycle(scpu, espresso_now(scpu));
      if (wake > espresso_now(scpu) && wake <= sim_state->int_horizon)
        {
          espresso_timer_update(mi, wake);
          int_req = mi->timer_pending;
          sim_state->int_cycle = wake;
        }
    }
  if (!int_req)
    return false;
  sim_state->csr_ecause = BREW_EXCEPTION_HWI;
  if (!sim_state->is_task_mode)
    return false;
  // TASK mode: an exception between instructions; csr_eaddr is where $tpc points.
  sim_state->csr_eaddr = sim_state->tpc;
  sim_state->is_task_mode = sim_state->nis_task_mode = false;
  sim_state->ll_valid = false;
  return true;
}

void espresso_model_init(sim_cpu *scpu)
{
  SIM_DESC sd = CPU_STATE(scpu);

  // sd is NULL when the model comes from --model (see brew_model_init).
  if (sd != NULL && STATE_VERBOSE_P(sd))
    sim_io_printf(sd, "Setting model to ESPRESSO\n");

  espresso_model_info *model_info = ZALLOC(espresso_model_info);
  BREW_SIM_CPU (scpu)->model_info = model_info;
  model_info->pmem_base = 0;
  model_info->pmem_limit = 0;
  model_info->dmem_base = 0;
  model_info->dmem_limit = 0;
  model_info->rom_buffer = NULL;
  model_info->ram_buffer = NULL;

  struct brew_model_functions *model_functions = &BREW_SIM_CPU (scpu)->sim_state.model_functions;
  model_functions->setup_sim = espresso_model_setup_sim;
  model_functions->setup_sd = espresso_model_setup_sd;
  model_functions->free_model_info = espresso_model_done;
  model_functions->read_mem = espresso_model_read_mem;
  model_functions->read_inst = espresso_model_read_inst;
  model_functions->write_mem = espresso_model_write_mem;
  model_functions->write_csr = espresso_model_write_csr;
  model_functions->read_csr = espresso_model_read_csr;
  model_functions->handle_exception = brew_model_handle_exception;
  model_functions->reset_cpu = espresso_model_reset_cpu;
  model_functions->handle_interrupt = espresso_model_handle_interrupt;
  model_functions->rsqrt_fp16 = brew_rsqrt_fp16;
  model_functions->rsqrt = brew_rsqrt;
  // The Espresso core implements only the type-less INT32 subset.
  BREW_SIM_CPU (scpu)->sim_state.no_types = true;

  // Set up the simulator for this CPU (sim_model_set calls us once per CPU).
  // That needs 'sd', which is only populated if the model is the default one
  // (set in sim_post_argv_init). If the model is specified on the command line,
  // sim_open in interp.c calls setup_sim after sim_config instead.
  if (sd != NULL)
    model_functions->setup_sim(sd, scpu);
}





// Create command-line options to define various aspects of the simulation

// Parses a device base address option. Returns false (after printing an error) if ARG isn't a 32-bit number.
static bool parse_base_addr(SIM_DESC sd, const char *option, const char *arg, uint32_t *addr)
{
  char *end;
  unsigned long long value;

  errno = 0;
  value = strtoull(arg, &end, 0);
  if (errno != 0 || end == arg || *end != '\0' || value > 0xffffffffULL)
    {
      sim_io_eprintf(sd, "invalid address for --%s: `%s'\n", option, arg);
      return false;
    }
  *addr = (uint32_t)value;
  return true;
}

static SIM_RC brew_option_handler(SIM_DESC sd, sim_cpu *scpu, int opt, char *arg, int is_command)
{
  switch (opt)
    {
    case OPTION_CONSOLE_BASE:
      if (!parse_base_addr(sd, "console-base", arg, &BREW_SIM_CPU (STATE_CPU(sd, 0))->console_base))
        return SIM_RC_FAIL;
      return SIM_RC_OK;

    case OPTION_SIMCTL_BASE:
      if (!parse_base_addr(sd, "simctl-base", arg, &BREW_SIM_CPU (STATE_CPU(sd, 0))->simctl_base))
        return SIM_RC_FAIL;
      return SIM_RC_OK;

    case OPTION_TIMING:
      if (strcmp(arg, "espresso") == 0)
        BREW_SIM_CPU (STATE_CPU(sd, 0))->timing_espresso = true;
      else if (strcmp(arg, "none") == 0)
        BREW_SIM_CPU (STATE_CPU(sd, 0))->timing_espresso = false;
      else
        {
          sim_io_eprintf(sd, "invalid --timing: `%s' (expected espresso or none)\n", arg);
          return SIM_RC_FAIL;
        }
      return SIM_RC_OK;

    case OPTION_NO_MULTIPLY:
      BREW_SIM_CPU (STATE_CPU(sd, 0))->sim_state.no_multiply = true;
      return SIM_RC_OK;

    case OPTION_NO_SHIFT:
      BREW_SIM_CPU (STATE_CPU(sd, 0))->sim_state.no_shift = true;
      return SIM_RC_OK;

    case OPTION_SCHEDULER_EXCEPTIONS:
      if (strcmp(arg, "reset") == 0)
        BREW_SIM_CPU (STATE_CPU(sd, 0))->scheduler_exc_reset = true;
      else if (strcmp(arg, "stop") == 0)
        BREW_SIM_CPU (STATE_CPU(sd, 0))->scheduler_exc_reset = false;
      else
        {
          sim_io_eprintf(sd, "invalid --scheduler-exceptions: `%s' (expected stop or reset)\n", arg);
          return SIM_RC_FAIL;
        }
      return SIM_RC_OK;

    case OPTION_ESPRESSO_ROM_FILE:
      if (arg == NULL) {
        sim_io_eprintf(sd, "FIXME: default ROM file is not implemented yet for --rom-file option\n");
        return SIM_RC_FAIL;
      }
      BREW_SIM_CPU (STATE_CPU(sd, 0))->rom_file_name = strdup(arg);
      return SIM_RC_OK;

    default:
      sim_io_eprintf(sd, "Unknown option %d\n", opt);
      return SIM_RC_FAIL;
    }
}

static const OPTION brew_options[] =
{
  {
    {"rom-file", optional_argument, NULL, OPTION_ESPRESSO_ROM_FILE },
    '\0',
    "FILE NAME",
    "Specify ROM firmware to load before executable. If not specified, no firmware is loaded.",
    brew_option_handler,
    NULL
  },
  {
    {"console-base", required_argument, NULL, OPTION_CONSOLE_BASE },
    '\0',
    "ADDRESS",
    "Base address of the console (UART) in the operating environment. Default 0x20000, as on the Anachron FPGA system.",
    brew_option_handler,
    NULL
  },
  {
    {"simctl-base", required_argument, NULL, OPTION_SIMCTL_BASE },
    '\0',
    "ADDRESS",
    "Base address of the simulator control device in the operating environment (a write ends the simulation with the "
    "written value as exit status). Default 0x20200, where the Anachron RTL test bench ends its simulation.",
    brew_option_handler,
    NULL
  },
  {
    {"timing", required_argument, NULL, OPTION_TIMING },
    '\0',
    "espresso|none",
    "Cycle model. 'espresso' times execution as the Espresso core would (a port of its RTL's fetch unit, execute "
    "stage and bus interface): --profile-model reports the cycles and Brew's profile where they went, --trace-insn "
    "the cycle each instruction retired. With --model espresso, memory decodes as on Espresso (8-bit "
    "non-DRAM bus with wait states below 0x04000000); with the default model, all memory is DRAM. Default none.",
    brew_option_handler,
    NULL
  },

  {
    {"no-multiply", no_argument, NULL, OPTION_NO_MULTIPLY },
    '\0',
    NULL,
    "The core has no multiplier: the multiply instructions raise exc_unknown_inst (an Espresso built without "
    "has_multiply). csr_capability reports MUL_SUPPORT accordingly.",
    brew_option_handler,
    NULL
  },
  {
    {"no-shift", no_argument, NULL, OPTION_NO_SHIFT },
    '\0',
    NULL,
    "The core has no barrel shifter: the shift instructions raise exc_unknown_inst (an Espresso built without "
    "has_shift). csr_capability reports SHIFT_SUPPORT accordingly.",
    brew_option_handler,
    NULL
  },
  {
    {"scheduler-exceptions", required_argument, NULL, OPTION_SCHEDULER_EXCEPTIONS },
    '\0',
    "stop|reset",
    "What an exception in SCHEDULER mode does in the operating environment. 'stop' (the default) stops the "
    "simulation with SIGTRAP; 'reset' restarts execution at address 0 in SCHEDULER mode, as the hardware does "
    "(the CSRs keep their values: csr_ecause has the cause).",
    brew_option_handler,
    NULL
  },

  { {NULL, no_argument, NULL, 0}, '\0', NULL, NULL, NULL, NULL }
};

SIM_RC brew_options_init(SIM_DESC sd)
{
  SIM_ASSERT(STATE_MAGIC (sd) == SIM_MAGIC_NUMBER);
  // Defaults for the options stored on the first CPU (allocated by now)
  BREW_SIM_CPU (STATE_CPU(sd, 0))->console_base = ANACHRON_UART_BASE;
  BREW_SIM_CPU (STATE_CPU(sd, 0))->simctl_base = ANACHRON_GPIO_4_BASE;
  if (sim_add_option_table (sd, NULL, brew_options) != SIM_RC_OK)
    return SIM_RC_FAIL;
  //sim_module_add_init_fn (sd, dv_sockser_init);
  //sim_module_add_uninstall_fn (sd, dv_sockser_uninstall);
  return SIM_RC_OK;
}
