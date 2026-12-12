#include "all.h"

/* No FPU class: every ArtISA register is a general-purpose 64-bit register and
 * the ISA's float instructions take their operands from GPRs, so Kw/Kl/Ks/Kd
 * all live in the same file. Floats are out of v0 scope, so nfpr is 0 and any
 * float class reaching the backend is an error rather than a silent mapping.
 */

bits
artisa_retregs(Ref r, int p[2])
{
	assert(rtype(r) == RCall);
	if (p) {
		p[0] = r.val & 3; /* number of GP return values */
		p[1] = 0;
	}
	if ((r.val & 3) == 0)
		return 0;
	return BIT(R0);
}

bits
artisa_argregs(Ref r, int p[2])
{
	bits b;
	int n;

	assert(rtype(r) == RCall);
	n = (r.val >> 4) & 15;
	if (p) {
		p[0] = n;
		p[1] = 0;
	}
	/* v0 ABI: six arguments in r10-r15, more than six is an error */
	if (n > 6)
		die("artisa: more than 6 arguments in a call");
	for (b=0; n--; )
		b |= BIT(R10+n);
	return b;
}

int
artisa_memargs(int op)
{
	(void)op;
	return 0;
}

void
artisa_abi(Fn *fn)
{
	(void)fn;
	die("artisa: ABI lowering (params/calls/returns) not implemented yet");
}
