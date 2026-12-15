#include "all.h"

/* ArtISA ABI lowering.
 *
 * The calling convention is FEASIBILITY.md 5.2, extended to the float bank:
 * arguments 1-6 arrive in r10-r15 (integers) or f10-f15 (doubles), the return
 * value comes back in r0 or f0, and nothing else crosses a call boundary in a
 * register. Only double precision exists, so class Ks is rejected by name
 * rather than mis-emitted. Struct passing, varargs and an environment pointer
 * are still not supported and die here.
 */

typedef struct Class Class;

struct Class {
	char cls;
	int reg;
};

/* Calls and returns carry their register usage in the RCall ref, laid out the
 * way QBE expects:
 *
 *   bits 0..1    GP return values (0 or 1)
 *   bits 2..3    FP return values (0 or 1)
 *   bits 4..7    GP arguments passed (0..6)
 *   bits 8..11   FP arguments passed (0..6)
 */
bits
artisa_retregs(Ref r, int p[2])
{
	bits b;
	int ngp, nfp;

	assert(rtype(r) == RCall);
	ngp = r.val & 3;
	nfp = (r.val >> 2) & 3;
	if (p) {
		p[0] = ngp;
		p[1] = nfp;
	}
	b = 0;
	while (ngp--)
		b |= BIT(R0);
	while (nfp--)
		b |= BIT(F0);
	return b;
}

bits
artisa_argregs(Ref r, int p[2])
{
	bits b;
	int ngp, nfp;

	assert(rtype(r) == RCall);
	ngp = (r.val >> 4) & 15;
	nfp = (r.val >> 8) & 15;
	if (p) {
		p[0] = ngp;
		p[1] = nfp;
	}
	if (ngp > 6)
		die("artisa: more than 6 arguments in a call");
	if (nfp > 6)
		die("artisa: more than 6 floating-point arguments in a call");
	b = 0;
	while (ngp--)
		b |= BIT(R10+ngp);
	while (nfp--)
		b |= BIT(F10+nfp);
	return b;
}

/* No argument is ever passed in memory: past six is an error, not a stack
 * slot, so the emitter never has to reserve a call area.
 */
int
artisa_memargs(int op)
{
	(void)op;
	return 0;
}

/* Classes of the argument list [i0, i1) of a parameter list or a call. Each
 * bank has its own six argument registers, but the total is still capped at
 * six so the old "more than six arguments" boundary stays where it was.
 */
static void
argsclass(Ins *i0, Ins *i1, Class *carg, int *pnp, int *pfp)
{
	Class *c;
	Ins *i;
	int ngp, nfp;

	ngp = 0;
	nfp = 0;
	for (i=i0, c=carg; i<i1; i++, c++) {
		switch (i->op) {
		case Opar:
		case Oarg:
			if (i->cls == Ks)
				die("artisa: single-precision floating point is not supported");
			if (KBASE(i->cls) == 1) {
				if (nfp >= 6)
					die("artisa: more than 6 floating-point arguments");
				*c = (Class){i->cls, F10+nfp};
				nfp++;
			} else {
				if (i->cls != Kw && i->cls != Kl)
					die("artisa: unsupported argument class");
				if (ngp >= 6)
					die("artisa: more than 6 arguments");
				*c = (Class){i->cls, R10+ngp};
				ngp++;
			}
			if (ngp + nfp > 6)
				die("artisa: more than 6 arguments");
			break;
		case Oparc:
		case Oargc:
			die("artisa: passing structs by value is not supported");
		case Opare:
		case Oarge:
			die("artisa: passing an env pointer is not supported");
		default:
			die("artisa: unsupported argument instruction %s",
				optab[i->op].name);
		}
	}
	*pnp = ngp;
	*pfp = nfp;
}

/* Lower the parameter list at the start of fn->start. The caller has found the
 * end of it in i1; the copies are left in insb for artisa_abi to splice in.
 */
static void
selpar(Fn *fn, Ins *i0, Ins *i1)
{
	Class *ca, *c;
	Ins *i;
	int ngp, nfp, cty;

	ca = alloc((i1-i0) * sizeof ca[0]);
	argsclass(i0, i1, ca, &ngp, &nfp);
	cty = (nfp << 8) | (ngp << 4);

	/* the live-in set at the head of the function is exactly the argument
	 * registers: spill asserts on it. */
	fn->reg = artisa_argregs(CALL(cty), 0);

	curi = &insb[NIns];
	for (i=i0, c=ca; i<i1; i++, c++)
		emit(Ocopy, c->cls, i->to, TMP(c->reg), R);
}

/* `ret %x` becomes `copy r0/f0, %x` plus a bare Jret0, which is what tells
 * the register allocator that the return register survives the edge.
 */
static void
selret(Blk *b)
{
	int j, k, cty;
	Ref r;

	j = b->jmp.type;
	if (!isret(j) || j == Jret0)
		return;
	if (j == Jretc)
		die("artisa: returning structs by value is not supported");
	k = j - Jretw;
	if (k == Ks)
		die("artisa: single-precision floating point is not supported");
	r = b->jmp.arg;
	if (k == Kd) {
		emit(Ocopy, k, TMP(F0), r, R);
		cty = 1 << 2;
	} else if (k == Kw || k == Kl) {
		emit(Ocopy, k, TMP(R0), r, R);
		cty = 1;
	} else
		die("artisa: unsupported return class");
	b->jmp.type = Jret0;
	b->jmp.arg = CALL(cty);
}

/* Lower one call and the Oarg instructions in front of it.
 *
 * emit() prepends, so the three groups are written in the reverse of the order
 * they execute: the return copy first, then the call, then the argument moves.
 */
static void
selcall(Ins *i0, Ins *i1)
{
	Class *ca, *c;
	Ins *i;
	int ngp, nfp, rty, cty;

	ca = alloc((i1-i0) * sizeof ca[0]);
	argsclass(i0, i1, ca, &ngp, &nfp);
	if (!req(i1->arg[1], R))
		die("artisa: struct return values are not supported");
	if (i1->cls == Ks)
		die("artisa: single-precision floating point is not supported");
	if (i1->cls == Kd) {
		emit(Ocopy, i1->cls, i1->to, TMP(F0), R);
		rty = 1 << 2;
	} else if (i1->cls == Kw || i1->cls == Kl) {
		emit(Ocopy, i1->cls, i1->to, TMP(R0), R);
		rty = 1;
	} else
		die("artisa: unsupported call result class");
	cty = (nfp << 8) | (ngp << 4) | rty;
	/* The copy is emitted even when the result is discarded (i1->to is
	 * then R, and the emitter writes nothing): spill.c finds the window in
	 * which a call's argument registers are live in the run of register
	 * copies after the call (dopm(), keyed on `(i-1)->op == Ocall`), so a
	 * call followed by no copy leaves r10-r15 unmarked -- "dead reg" in
	 * spill.c:439. Every other target emits it unconditionally too. */
	emit(Ocall, 0, R, i1->arg[0], CALL(cty));
	for (i=i0, c=ca; i<i1; i++, c++)
		emit(Ocopy, c->cls, TMP(c->reg), i->arg[0], R);
}

void
artisa_abi(Fn *fn)
{
	Blk *b;
	Ins *i, *i0;
	int n0, n1, ioff;

	if (fn->vararg)
		die("artisa: variadic functions are not supported");

	/* lower parameters: the start block begins with the Opar list */
	b = fn->start;
	for (i=b->ins; i<&b->ins[b->nins]; i++)
		if (!ispar(i->op))
			break;
	selpar(fn, b->ins, i);
	n0 = &insb[NIns] - curi;
	ioff = i - b->ins;
	n1 = b->nins - ioff;
	vgrow(&b->ins, n0+n1);
	icpy(b->ins+n0, b->ins+ioff, n1);
	icpy(b->ins, curi, n0);
	b->nins = n0+n1;

	/* lower calls and returns */
	for (b=fn->start; b; b=b->link) {
		curi = &insb[NIns];
		selret(b);
		for (i=&b->ins[b->nins]; i!=b->ins;)
			switch ((--i)->op) {
			default:
				emiti(*i);
				break;
			case Ocall:
				/* walk back over this call's arguments */
				for (i0=i; i0>b->ins; i0--)
					if (!isarg((i0-1)->op))
						break;
				selcall(i0, i);
				i = i0;
				break;
			case Oarg:
			case Oargc:
			case Oargsb:
			case Oargub:
			case Oargsh:
			case Oarguh:
				die("artisa: argument outside a call");
			}
		idup(b, curi, &insb[NIns]-curi);
	}

	if (debug['A']) {
		fprintf(stderr, "\n> After ABI lowering:\n");
		printfn(fn, stderr);
	}
}
