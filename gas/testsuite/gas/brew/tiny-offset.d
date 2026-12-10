#as:
#objdump:-dr
#source:tiny-offset.s

.*tiny-offset.o:     file format elf32-brew


Disassembly of section \.text:

00000000 <a>:
   0:	fd 1d       	\$r1 <- mem32\[\$sp - tiny 8 \(0xfffffff8\)\]
   2:	05 1d       	\$r1 <- mem32\[\$sp \+ tiny 8 \(0x8\)\]
   4:	fd 1d       	\$r1 <- mem32\[\$sp - tiny 8 \(0xfffffff8\)\]
   6:	fd 1d       	\$r1 <- mem32\[\$sp - tiny 8 \(0xfffffff8\)\]
   8:	fd 1d       	\$r1 <- mem32\[\$sp - tiny 8 \(0xfffffff8\)\]
   a:	fe 2c       	mem32\[\$fp - tiny 4 \(0xfffffffc\)\] <- \$r2
   c:	fe 2c       	mem32\[\$fp - tiny 4 \(0xfffffffc\)\] <- \$r2
   e:	02 2c       	mem32\[\$fp \+ tiny 4 \(0x4\)\] <- \$r2
  10:	81 1d       	\$r1 <- mem32\[\$sp - tiny 256 \(0xffffff00\)\]
  12:	7f 1d       	\$r1 <- mem32\[\$sp \+ tiny 252 \(0xfc\)\]
  14:	f2 1d       	\$r1 <- mem32\[\$fp - tiny 28 \(0xffffffe4\)\]
  16:	e1 1e       	inv\[\$r1\]
  18:	e1 1f 04 00 	inv\[\$r1 \+ 4 \(0x4\)\]
