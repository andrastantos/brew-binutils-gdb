# The Espresso cycle model around memory-indirect jumps ($pc, $tpc <- mem32,
# call mem32, decided when the load returns) back to back with other
# branches. In SCHEDULER mode, $tpc <- mem32 only loads $tpc and goes on with
# the next instruction (the RTL took the loaded word as $spc too, until
# anachron 2026-12-09). Each block adds a bit to $r9, so the exit status is 0
# only if no wrong path ran. The trace gives the cycle each instruction
# retired, counted from reset (the RTL test bench's trace prints them 9 later).
# mach: brew
# sim: --model espresso --environment operating --timing=espresso --trace-insn
# ld: --section-start=.reset=0 -Ttext=0x08000000 -e 0
# status: 0
# output: *\[113\] $spc: 0x0 *\[157\] $spc: 0x8000000 *\[160\] $spc: 0x8000006 *\[163\] $spc: 0x800000c *
# output: \[169\] $spc: 0x8000012 *\[170\] $spc: 0x8000016 *\[180\] $spc: 0x800001c *\[181\] $spc: 0x8000020 *
# output: \[191\] $spc: 0x8000026 *\[192\] $spc: 0x800002a *\[202\] $spc: 0x8000030 *\[203\] $spc: 0x8000034 *
# output: \[213\] $spc: 0x800003a *\[214\] $spc: 0x800003e *\[224\] $spc: 0x8000044 *\[225\] $spc: 0x8000048 *
# output: \[235\] $spc: 0x800004e *\[236\] $spc: 0x8000052 *\[246\] $spc: 0x8000058 *\[247\] $spc: 0x800005c *
# output: \[257\] $spc: 0x8000062 *\[258\] $spc: 0x8000066 *\[270\] $spc: 0x800006c *\[276\] $spc: 0x8000070 *
# output: \[282\] $spc: 0x800007e *\[290\] $spc: 0x8000084 *\[296\] $spc: 0x800008e *\[304\] $spc: 0x8000094 *
# output: \[310\] $spc: 0x800009e *\[318\] $spc: 0x80000aa *\[326\] $spc: 0x80000b0 *\[330\] $spc: 0x8000160 *
# output: \[343\] $spc: 0x80000b4 *\[347\] $spc: 0x8000160 *\[355\] $spc: 0x80000b8 *\[363\] $spc: 0x80000be *
# output: \[364\] $spc: 0x80000c2 *\[377\] $spc: 0x80000cc *\[384\] $spc: 0x80000d0 *\[392\] $spc: 0x80000da *
# output: \[400\] $spc: 0x80000e0 *\[407\] $spc: 0x80000e4 *\[411\] $spc: 0x80000e8 *\[414\] $spc: 0x80000ee *
# output: \[427\] $spc: 0x80000fa *\[433\] $spc: 0x8000104 *\[435\] $spc: 0x800010a *\[443\] $spc: 0x800010e *
# output: \[449\] $spc: 0x8000118 *\[451\] $spc: 0x800011e *\[459\] $spc: 0x800012c *\[467\] $spc: 0x8000132 *
# output: \[473\] $spc: 0x8000136 *\[481\] $spc: 0x800013c *\[487\] $spc: 0x8000140 *\[493\] $spc: 0x8000146 *
# output: \[499\] $spc: 0x800014a *\[505\] $spc: 0x800014e *\[508\] $spc: 0x8000154 *\[516\] $spc: 0x8000162 *
# output: \[519\] $spc: 0x8000168 *

.section .reset,"ax"
        $pc <- 0x08000000

.text
	$r6 <- 0x08000800
	$r9 <- 0
	$r1 <- A1
	mem[$r6 + 0] <- $r1
	$r1 <- A2
	mem[$r6 + 4] <- $r1
	$r1 <- B1
	mem[$r6 + 8] <- $r1
	$r1 <- C1
	mem[$r6 + 12] <- $r1
	$r1 <- D1
	mem[$r6 + 16] <- $r1
	$r1 <- E1
	mem[$r6 + 20] <- $r1
	$r1 <- F1
	mem[$r6 + 24] <- $r1
	$r1 <- FN
	mem[$r6 + 28] <- $r1
	$r1 <- 0x1234
	mem[$r6 + 32] <- $r1
	$r1 <- G1
	mem[$r6 + 36] <- $r1

# 1. indirect jump directly followed by another one (wrong path), target is an indirect jump
	$pc <- mem[$r6 + 0]
	$pc <- mem[$r6 + 4]          # wrong path
	$r9 <- $r9 + 1000            # wrong path
A1:
	$r9 <- $r9 + 1
	$pc <- mem[$r6 + 4]          # indirect jump at the target of an indirect jump
	$r9 <- $r9 + 2000
A2:
	$r9 <- $r9 + 2
# 2. indirect jump to a direct jump, to a return
	$pc <- mem[$r6 + 8]
	$r9 <- $r9 + 3000
B1:
	$pc <- B2                    # direct jump right at the target
	$r9 <- $r9 + 4000
B2:
	$r9 <- $r9 + 4
	call mem[$r6 + 28]           # FN returns at once
	call mem[$r6 + 28]           # back-to-back calls through memory
	$r9 <- $r9 + 8
# 3. $tpc <- mem (no branch in SCHEDULER mode) followed by branches
	$tpc <- mem[$r6 + 32]
	if $r9 == $r9 $pc <- C0      # conditional branch right after it
	$r9 <- $r9 + 5000
C0:
	$tpc <- mem[$r6 + 32]
	$pc <- mem[$r6 + 12]         # indirect jump right after it
	$r9 <- $r9 + 6000
C1:
	$r9 <- $r9 + 16
	$tpc <- mem[$r6 + 32]
	$tpc <- mem[$r6 + 32]        # two in a row
	$r9 <- $r9 + 32
# 4. direct and conditional branches whose target or fall-through is an indirect jump
	$pc <- D0
	$r9 <- $r9 + 7000
D0:
	$pc <- mem[$r6 + 16]
	$r9 <- $r9 + 8000
D1:
	$r9 <- $r9 + 64
	if $r9 != $r9 $pc <- E0      # not taken: falls into an indirect jump
	$pc <- mem[$r6 + 20]
E0:
	$r9 <- $r9 + 9000
E1:
	$r9 <- $r9 + 128
	if $r9 == $r9 $pc <- F0      # taken: the indirect jump in its shadow must not run
	$pc <- mem[$r6 + 24]
	$r9 <- $r9 + 10000
F0:
	$r9 <- $r9 + 256
	$pc <- mem[$r6 + 24]
F1:
	$r9 <- $r9 + 512
# 5. indirect jump to the next instruction, twice
	$pc <- mem[$r6 + 36]
G1:
	$r1 <- G2
	mem[$r6 + 40] <- $r1
	$pc <- mem[$r6 + 40]
G2:
	$r9 <- $r9 + 1024
	$pc <- EXIT                  # same length as the rig's terminator store
1:	$pc <- 1b
FN:
	$pc <- $lr
EXIT:
	$r9 <- $r9 - 2047
	$r1 <- 0x20200
	mem32[$r1] <- $r9
2:	$pc <- 2b
