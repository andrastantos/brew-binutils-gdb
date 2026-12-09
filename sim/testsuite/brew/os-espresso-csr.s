# The Espresso model's CSRs (anachron docs/cpu_espresso/csr_summary.rst)
# bus_if_cfg_reg resets to 0x80 and keeps bits 12..0, unused addresses read 0
# and ignore writes, DMA config keeps bits 6..0 and a channel is active from
# its address write until its next config write, spltbus_cfg reads back, the
# timer counts, and in TASK mode an access to x goes to x | 0x8000.
# Exit status 0 if all pass, otherwise the number of the failing check.
# mach: brew
# sim: --model espresso --environment operating
# ld: -Ttext=0
# status: 0
# output:

.include "os-utils.inc"

    .macro check n
        $r0 <- \n
        if $r1 != $r2 $pc <- fail
    .endm

.text
    .global _start
    _start:
        # 1. bus_if_cfg_reg resets to 0x80
        $r1 <- csr[0x200]
        $r2 <- 0x80
        check 1
        # 2. it keeps bits 12..0
        $r3 <- -1
        csr[0x200] <- $r3
        $r1 <- csr[0x200]
        $r2 <- 0x1fff
        check 2
        # 3. an unused address (an event counter of Espresso V0) reads 0 and ignores writes
        csr[-32512] <- $r3
        $r1 <- csr[-32512]
        $r2 <- 0
        check 3
        # 4. DMA channel 1's config keeps bits 6..0
        csr[0x306] <- $r3
        $r1 <- csr[0x306]
        $r2 <- 0x7f
        check 4
        # 5. writing the address activates the channel: status bit 0
        $r4 <- 0x08001000
        csr[0x304] <- $r4
        $r1 <- csr[0x307]
        $r2 <- 1
        check 5
        # 6. the address reads back
        $r1 <- csr[0x304]
        $r2 <- $r4
        check 6
        # 7. a config write deactivates it
        csr[0x306] <- $r3
        $r1 <- csr[0x307]
        $r2 <- 0
        check 7
        # 8. spltbus_cfg reads back as written
        $r4 <- 0x12345679
        csr[0x500] <- $r4
        $r1 <- csr[0x500]
        $r2 <- $r4
        check 8
        # 9. the timer counts: two reads of a 1000-cycle timer differ
        $r4 <- 1000
        csr[0x400] <- $r4
        $r1 <- csr[0x400]
        $r2 <- csr[0x400]
        $r0 <- 9
        if $r1 == $r2 $pc <- fail
        # 10. in TASK mode csr[0x80] is 0x8080 (unused): the task writes pmem_base
        # and reads it back as 0 (then exits through swi 3)
        $r4 <- task
        $tpc <- $r4
        stm
        $r2 <- 0
        $r0 <- 10
        if $r5 != $r2 $pc <- fail
        # 11. pmem_base is unchanged
        $r1 <- csr[0x80]
        check 11
        os_exit 0
    fail:
        $r1 <- 0x20200
        mem32[$r1] <- $r0
    1:
        $pc <- 1b

    task:
        $r6 <- 0x400
        csr[0x80] <- $r6
        $r5 <- csr[0x80]
        swi 3
