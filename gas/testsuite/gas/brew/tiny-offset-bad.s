# Tiny offsets out of range, or symbolic after a '-'.
	$r1 <- mem32[$sp + tiny 256]
	$r1 <- mem32[$sp - tiny 260]
	mem32[$fp + tiny -260] <- $r1
	$r1 <- mem32[$sp - tiny x]
	$r1 <- mem32[$sp + tiny 6]
