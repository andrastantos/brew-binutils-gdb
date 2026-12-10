# On the Espresso model the core implements only the type-less subset, so popcnt
# raises exc_unknown_inst (0x30). With --scheduler-exceptions=reset an
# exception in SCHEDULER mode restarts execution at address 0, as on the
# hardware, with the cause in csr_ecause (0 after a reset).
# mach: brew
# sim: --model espresso --environment operating --scheduler-exceptions=reset
# ld: -Ttext=0
# status: 48
# output:

.include "os-utils.inc"

.text
    .global _start
    _start:
        $r1 <- csr[0]           # csr_ecause: 0 after reset, the cause after a restart
        if $r1 != 0 $pc <- restarted
        $r2 <- popcnt $r3
        os_exit 1               # popcnt executed
    restarted:
        $r2 <- 0x20200          # exit with the cause
        mem32[$r2] <- $r1
    1:
        $pc <- 1b
