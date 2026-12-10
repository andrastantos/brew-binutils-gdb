# By default an exception in SCHEDULER mode stops the simulation with SIGTRAP
# (here exc_unknown_inst from popcnt, which the Espresso core lacks), as on
# the default model; os-espresso-restart.s has the hardware's restart.
# mach: brew
# sim: --model espresso --environment operating
# ld: -Ttext=0
# status: 5
# output: *signal 5*

.include "os-utils.inc"

.text
    .global _start
    _start:
        $r1 <- csr[0]
        if $r1 != 0 $pc <- restarted
        $r2 <- popcnt $r3
        os_exit 1               # popcnt executed
    restarted:
        os_exit 2               # restarted instead of stopping
