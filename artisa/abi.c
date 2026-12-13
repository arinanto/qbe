#include "all.h"

/* ArtISA ABI lowering.
 *
 * The calling convention is FEASIBILITY.md 5.2: arguments 1-6 arrive in
 * r10-r15, the return value comes back in r0, and nothing else crosses a call
 * boundary in a register. There is no floating point (nfpr is 0), no struct
 * passing, no varargs and no environment pointer, so everything that would need
 * one of those dies here rather than reaching the instruction selector with a
 * class it cannot represent.
 */

typedef struct Class Class;

struct Class {
	char cls;
	int reg;
};

/* Calls and returns carry their register usage in the RCall ref, laid out the
 * way QBE expects: two bits for the number of GP return values, four bits (at
 * offset 4) for the number of GP arguments. There is no FPR field to fill.
 */
bits
artisa_retregs(Ref r, int p[2])
{
	assert(rtype(r) == RCall);
	if (p) {
		p[0] = r.val & 3;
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
	if (n > 6)
		die("artisa: more than 6 arguments in a call");
	for (b=0; n--; )
		b |= BIT(R10+n);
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

/* Classes of the argument list [i0, i1) of a parameter list or a call. This is
 * rv64's argsclass with every float, struct, vararg and env case removed: what
 * is left is a running index into r10-r15.
 */
static void
argsclass(Ins *i0, Ins *i1, Class *carg, int *pnp)
{
	Class *c;
	Ins *i;
	int n;

	for (i=i0, c=carg, n=0; i<i1; i++, c++) {
		switch (i->op) {
		case Opar:
		case Oarg:
			*c = (Class){i->cls, R10+n};
			n++;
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
	if (n > 6)
		die("artisa: more than 6 arguments");
	*pnp = n;
}

/* Lower the parameter list at the start of fn->start. The caller has found the
 * end of it in i1; the copies are left in insb for artisa_abi to splice in.
 */
static void
selpar(Fn *fn, Ins *i0, Ins *i1)
{
	Class *ca, *c;
	Ins *i;
	int n;

	ca = alloc((i1-i0) * sizeof ca[0]);
	argsclass(i0, i1, ca, &n);

	/* the live-in set at the head of the function is exactly the argument
	 * registers: spill asserts on it. */
	fn->reg = artisa_argregs(CALL(n<<4), 0);

	curi = &insb[NIns];
	for (i=i0, c=ca; i<i1; i++, c++)
		emit(Ocopy, c->cls, i->to, TMP(c->reg), R);
}

/* `ret %x` becomes `copy r0, %x` plus a bare Jret0, which is what tells the
 * register allocator that r0 survives the edge.
 */
static void
selret(Blk *b)
{
	int j;
	Ref r;

	j = b->jmp.type;
	if (!isret(j) || j == Jret0)
		return;
	if (j == Jretc)
		die("artisa: returning structs by value is not supported");
	if (j == Jrets || j == Jretd)
		die("artisa: floating point returns are not supported");
	assert(j == Jretw || j == Jretl);
	r = b->jmp.arg;
	emit(Ocopy, j - Jretw, TMP(R0), r, R);
	b->jmp.type = Jret0;
	b->jmp.arg = CALL(1);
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
	int n, cty;

	ca = alloc((i1-i0) * sizeof ca[0]);
	argsclass(i0, i1, ca, &n);
	if (!req(i1->arg[1], R))
		die("artisa: struct return values are not supported");
	if (i1->cls != Kw && i1->cls != Kl)
		die("artisa: floating point call results are not supported");
	cty = n << 4 | 1;
	/* The copy is emitted even when the result is discarded (i1->to is
	 * then R, and the emitter writes nothing): spill.c finds the window in
	 * which a call's argument registers are live in the run of register
	 * copies after the call (dopm(), keyed on `(i-1)->op == Ocall`), so a
	 * call followed by no copy leaves r10-r15 unmarked -- "dead reg" in
	 * spill.c:439. Every other target emits it unconditionally too. */
	emit(Ocopy, i1->cls, i1->to, TMP(R0), R);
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
