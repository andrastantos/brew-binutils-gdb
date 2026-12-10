# The Espresso cycle model with Espresso's memory map, on the RTL test bench's
# program layout - a jump at 0 in ROM (8-bit non-DRAM bus, 15 wait states),
# code in DRAM - running loads back to back. The trace gives the cycle each
# instruction retired, counted from reset; the RTL test bench's trace
# (anachron rtl/espresso, built with ESPRESSO_TRACE) prints the same cycles
# 9 later (it counts from the start of simulation).
# mach: brew
# sim: --model espresso --environment operating --timing=espresso --trace-insn
# ld: --section-start=.reset=0 -Ttext=0x08000000 -e 0
# status: 0
# output: *\[113\] $spc: 0x0 *\[157\] $spc: 0x8000000 *\[160\] $spc: 0x8000006 *\[163\] $spc: 0x800000c *
# output: \[166\] $spc: 0x8000012 *\[169\] $spc: 0x8000018 *\[172\] $spc: 0x800001e *\[175\] $spc: 0x8000024 *
# output: \[178\] $spc: 0x800002a *\[186\] $spc: 0x8000030 *\[193\] $spc: 0x8000034 *\[200\] $spc: 0x8000036 *
# output: \[208\] $spc: 0x800003a *\[215\] $spc: 0x800003c *\[223\] $spc: 0x8000040 *\[230\] $spc: 0x8000042 *
# output: \[238\] $spc: 0x8000046 *\[245\] $spc: 0x8000048 *\[253\] $spc: 0x800004c *\[262\] $spc: 0x800004e *
# output: \[270\] $spc: 0x8000052 *\[271\] $spc: 0x8000054 *\[276\] $spc: 0x800005a *

.include "os-utils.inc"

.section .reset,"ax"
        $pc <- 0x08000000

.text
    .global _start
    _start:
        $r1 <- 0x08000000
        $r2 <- 3
        $r6 <- 0x08000800
        $r7 <- 5
        $r3 <- 1
        $r4 <- 2
        $r5 <- 0
        $sp <- 0x08000000
        .rept 6
        $r3 <- mem[$r1 + 4]
        $r4 <- mem[tiny $sp + 4]
        .endr
        os_exit 0
