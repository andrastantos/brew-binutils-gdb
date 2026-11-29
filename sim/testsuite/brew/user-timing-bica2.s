# --timing=bica with --bica-icache - two ways, next-line prefetch and an
# assembler that takes a whole instruction at once. Prefetch turns 5 of
# the 6 cold misses into prefetched lines; a sixth prefetch starts at the
# end, after the exit syscall (a taken branch) abandoned the fifth.
# mach: brew
# sim: -v --timing=bica --bica-icache=ways=2,prefetch=1,assemble=3 --profile-model
# output: *pass\n*Bica Timing (--timing=bica: lines=8,line=16,ways=2,width=2,latency=1,assemble=3,prefetch=1,redirect=1)\n
# output: *Total cycles: * 111\n*Misses (line fills): * 1 *Prefetched lines: * 6\n*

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
