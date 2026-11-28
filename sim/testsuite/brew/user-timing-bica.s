# --timing=bica, Espresso with an instruction cache instead of its
# instruction buffer, with the default cache (8 lines of 16 bytes,
# direct-mapped) - the program of user-timing.s, 120 cycles on Espresso.
# Taken branches that hit cost 7 cycles instead of 10, the cold misses
# fill 6 lines. The cycle counts are the model's (there is no Bica RTL).
# mach: brew
# sim: -v --timing=bica --profile-model
# output: *pass\n*Bica Timing (--timing=bica: lines=8,line=16,ways=1,width=2,latency=1,assemble=1,prefetch=0,redirect=1)\n
# output: *Total cycles: * 109\n*Instructions entering execute: * 30\n
# output: *Refill after a taken branch: * 17 *Misses (line fills): * 6 *

.text
    .global _start
    _start:
        $r1 <- 3
        $r2 <- 0
        $r6 <- data
    loop:
        $r2 <- $r2 + $r1
        $r2 <- $r2 + $r1
        $r3 <- mem[$r6]
        $r3 <- $r3 + $r2
        $r5 <- $r3 * $r1
        $r1 <- tiny $r1 - 1
        if $r1 != 0 $pc <- loop
        $r4 <- 1
        $r5 <- pass_str
        $r6 <- 5
        syscall
        .hword 5        # SYS_write
        $r4 <- 0
        syscall
        .hword 1        # SYS_exit

.data
    data:
        .word 7
    pass_str:
        .ascii "pass\n"
