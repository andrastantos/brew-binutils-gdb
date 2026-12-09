# The Espresso model's timer interrupt. In TASK mode woi waits for it and it
# is taken as exc_hwi (0x10) between instructions; in SCHEDULER mode woi waits
# and the interrupt only sets csr_ecause. Exit status 0 if all pass, otherwise
# the number of the failing check.
# mach: brew
# sim: --model espresso --environment operating
# ld: -Ttext=0
# status: 0
# output:

.include "os-utils.inc"

.text
    .global _start
    _start:
        $r4 <- 500
        csr[0x400] <- $r4       # limit 499: every 500 cycles
        $r4 <- 1
        csr[0x402] <- $r4       # interrupt enabled
        # 1. TASK mode: woi, then the interrupt is taken as exc_hwi
        $r4 <- task
        $tpc <- $r4
        stm
        $r1 <- csr[0]
        $r2 <- 0x10
        $r0 <- 1
        if $r1 != $r2 $pc <- fail
        # 2. csr_eaddr is where $tpc points: the instruction after the woi
        $r1 <- csr[1]
        $r2 <- task_after_woi
        $r0 <- 2
        if $r1 != $r2 $pc <- fail
        # 3. the interrupt stays pending (level) until cleared
        $r1 <- csr[0x401]
        $r2 <- 1
        $r0 <- 3
        if $r1 != $r2 $pc <- fail
        $r4 <- 1
        csr[0x401] <- $r4       # clear it
        $r1 <- csr[0]           # a pending request set csr_ecause again; clear it
        $r1 <- csr[0]
        $r2 <- 0
        $r0 <- 4                # 4. no request: csr_ecause stays clear
        if $r1 != $r2 $pc <- fail
        # 5. SCHEDULER mode: woi waits for the next one, which sets csr_ecause
        woi
        $r1 <- csr[0]
        $r2 <- 0x10
        $r0 <- 5
        if $r1 != $r2 $pc <- fail
        os_exit 0
    fail:
        $r1 <- 0x20200
        mem32[$r1] <- $r0
    1:
        $pc <- 1b

    task:
        woi
    task_after_woi:
        $pc <- task_after_woi
