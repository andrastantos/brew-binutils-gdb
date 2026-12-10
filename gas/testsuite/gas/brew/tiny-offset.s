# The sign of a tiny offset in every spelling (objdump prints negative ones
# as $rA - tiny N), the field's limits and inv's spelling.
a:
	$r1 <- mem32[$sp - tiny 8]
	$r1 <- mem32[$sp + tiny 8]
	$r1 <- mem32[tiny $sp - 8]
	$r1 <- mem32[tiny $sp + -8]
	$r1 <- mem32[$sp + tiny -8]
	mem32[$fp - tiny 4] <- $r2
	mem32[tiny $fp - 4] <- $r2
	mem32[$fp - tiny -4] <- $r2
	$r1 <- mem32[$sp - tiny 256]
	$r1 <- mem32[$sp + tiny 252]
	$r1 <- mem32[$fp - tiny (b - a)]
	inv[$r1]
	inv[$r1 + 4]
b:
