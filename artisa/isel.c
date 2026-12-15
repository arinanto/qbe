#include "all.h"

/* Instruction selection for ArtISA.
 *
 * The target is two-address, but the conversion is the emitter's job (amd64's
 * `-`/`+` format protocol, copied in emit.c), not this pass's: selection only
 * has to leave operands in a form the emitter understands. That is a register,
 * a slot, or an address -- constants are always materialised into a temporary
 * here, because ArtISA's immediate form of an ALU instruction is a separate
 * mnemonic (add vs addi) and the emitter would have to test for it anyway.
 *
 * 32-bit values. ArtISA has no 32-bit ALU: add/sub/mul/... are 64-bit, so a
 * `w` operation has to be defined by a convention. The one this backend uses
 * is that a Kw value is stored *sign-extended* in its 64-bit register. That
 * buys three things at once:
 *
 *   - `cmps` (i64) on two w values is the signed 32-bit compare;
 *   - `cmp` (u64) on two w values is the unsigned 32-bit compare, because
 *     sign-extending a 32-bit value is monotone in its unsigned order (the top
 *     bit decides which half of the range it lands in);
 *   - `jez`/`jnz` on a w value test the whole register, which is the same as
 *     testing the 32 bits, since sign-extending 0 gives 0 and nothing else
 *     gives 0.
 *
 * So the emitter re-establishes the convention with `sxtw` (shli/shrsi, two
 * words) after the operations that break it: add, sub, mul, shl, shr and the
 * unsigned divisions. and/or/xor/neg/divs preserve it, and so do the loads,
 * which sign-extend where the width is narrow.
 */

static int
memarg(Ref *r, int op, Ins *i)
{
	if (isload(op) || op == Ocall)
		return r == &i->arg[0];
	if (isstore(op))
		return r == &i->arg[1];
	return 0;
}

/* Leave *r in a form the emitter accepts, possibly by emitting a conversion in
 * front of the instruction being selected. k is the class the operand is used
 * at, which is not always the class of the temporary holding it.
 */
static void
fixarg(Ref *r, int k, Ins *i, Fn *fn)
{
	Ref r0, r1;
	int s, op;

	r0 = r1 = *r;
	op = i ? i->op : Ocopy;
	switch (rtype(r0)) {
	case RCon:
		if (k == Ks)
			die("artisa: single-precision floating point is not supported");
		/* a symbol stays a constant in an address position: the emitter
		 * turns it into `lpc`, which is one word and position
		 * independent. Everything else is loaded into a temporary. */
		if (fn->con[r0.val].type == CAddr && memarg(r, op, i))
			break;
		if (KBASE(k) == 1 && fn->con[r0.val].type == CAddr)
			die("artisa: floating point address constant");
		r1 = newtmp("isel", k, fn);
		emit(Ocopy, k, r1, r0, R);
		break;
	case RTmp:
		if (isreg(r0))
			break;
		s = fn->tmp[r0.val].slot;
		if (s != -1) {
			/* a temporary with a slot: spill, or an aggregate that
			 * lives in the frame. As a memory operand the slot is
			 * the address; anywhere else it needs Oaddr. */
			if (memarg(r, op, i)) {
				r1 = SLOT(s);
				break;
			}
			r1 = newtmp("isel", k, fn);
			emit(Oaddr, k, r1, SLOT(s), R);
			break;
		}
		if (k < 0)
			/* a negative class (Kx "any", or parse.c's Ke
			 * "erroneous") means the operand position does not
			 * constrain the class: nothing to convert */
			break;
		if (k == Ks)
			die("artisa: single-precision floating point is not supported");
		if (k == Kw && fn->tmp[r0.val].cls == Kl) {
			/* the value is only known 64-bit, but it is used as a
			 * w: take its low half, sign-extended. */
			r1 = newtmp("isel", k, fn);
			emit(Oextsw, Kl, r1, r0, R);
		} else
			assert(k == fn->tmp[r0.val].cls);
		break;
	case RSlot:
		/* already a memory operand; the emitter handles it */
		break;
	default:
		/* R ("no operand"), RCall and RType appear in positions the
		 * emitter ignores */
		break;
	}
	*r = r1;
}

/* to = !to. The xor is emitted first, so it executes second: the comparison
 * being selected writes the fresh temporary, and the xor turns it into the
 * original destination. */
static void
negate(Ref *pr, Fn *fn)
{
	Ref r, c;

	r = newtmp("isel", Kw, fn);
	c = newtmp("isel", Kw, fn);
	emit(Oxor, Kw, *pr, r, c);
	emit(Ocopy, Kw, c, getcon(1, fn), R);
	*pr = r;
}

/* Comparisons that QBE wants as a 0/1 value. ArtISA has `cmp`/`cmps`, which
 * write -1/0/+1 into a *third* register -- so ordering is three instructions
 * with no copy (cmps, shrsi to keep the sign, andi to make it 0/1) and the
 * equality cases go through xor + reqz, as on rv64.
 */
static void
selcmp(Ins i, int k, int op, Fn *fn)
{
	Ins *icmp;
	Ref r;
	int sign, swap, neg;

	switch (op) {
	case Cieq:
	case Cine:
		r = newtmp("isel", k, fn);
		emit(op == Cieq ? Oreqz : Ornez, i.cls, i.to, r, R);
		emit(Oxor, k, r, i.arg[0], i.arg[1]);
		icmp = curi;
		fixarg(&icmp->arg[0], k, icmp, fn);
		fixarg(&icmp->arg[1], k, icmp, fn);
		return;
	case Cisge: sign = 1, swap = 0, neg = 1; break;
	case Cisgt: sign = 1, swap = 1, neg = 0; break;
	case Cisle: sign = 1, swap = 1, neg = 1; break;
	case Cislt: sign = 1, swap = 0, neg = 0; break;
	case Ciuge: sign = 0, swap = 0, neg = 1; break;
	case Ciugt: sign = 0, swap = 1, neg = 0; break;
	case Ciule: sign = 0, swap = 1, neg = 1; break;
	case Ciult: sign = 0, swap = 0, neg = 0; break;
	default:
		die("artisa: unsupported comparison");
	}
	/* both relations reduce to "less than" after a swap, with a negate on
	 * top for the ones that mean "not less than" */
	i.op = sign ? Ocsltl : Ocultl;
	if (swap) {
		r = i.arg[0];
		i.arg[0] = i.arg[1];
		i.arg[1] = r;
	}
	if (neg)
		negate(&i.to, fn);
	emiti(i);
	icmp = curi;
	fixarg(&icmp->arg[0], k, icmp, fn);
	fixarg(&icmp->arg[1], k, icmp, fn);
}

/* -x on a double is an exact sign-bit flip, which ArtISA has no float
 * instruction for. Move the bits to a GP register, xor the sign bit there,
 * and move them back; QBE's allocator supplies both integer temporaries.
 */
static void
negd(Ins i, Fn *fn)
{
	Ins *ic, *ix;
	Ref g0, g1;

	g0 = newtmp("isel", Kl, fn);
	g1 = newtmp("isel", Kl, fn);
	emit(Ocast, Kd, i.to, g1, R);
	emit(Oxor, Kl, g1, g0, getcon(INT64_MIN, fn));
	ix = curi;
	emit(Ocast, Kl, g0, i.arg[0], R);
	ic = curi;
	fixarg(&ix->arg[1], Kl, ix, fn);
	fixarg(&ic->arg[0], Kd, ic, fn);
}

static void
sel(Ins i, Fn *fn)
{
	Ins *i0;
	int ck, cc;

	if (INRANGE(i.op, Oalloc, Oalloc1)) {
		i0 = curi - 1;
		salloc(i.to, i.arg[0], fn);
		fixarg(&i0->arg[0], Kl, i0, fn);
		return;
	}
	if (iscmp(i.op, &ck, &cc)) {
		if (KBASE(ck) == 1) {
			if (ck != Kd)
				die("artisa: single-precision floating point is not supported");
			/* keep the comparison op for emit.c, which has the
			 * ISA's feq/flt/fle (IEEE, 0/1) to build it from */
			emiti(i);
			i0 = curi;
			fixarg(&i0->arg[0], ck, i0, fn);
			fixarg(&i0->arg[1], ck, i0, fn);
			return;
		}
		selcmp(i, ck, cc, fn);
		return;
	}
	if (i.op == Oneg && KBASE(i.cls) == 1) {
		if (i.cls != Kd)
			die("artisa: single-precision floating point is not supported");
		negd(i, fn);
		return;
	}
	if (i.op != Onop) {
		emiti(i);
		i0 = curi; /* fixarg() can change curi */
		fixarg(&i0->arg[0], argcls(&i, 0), i0, fn);
		fixarg(&i0->arg[1], argcls(&i, 1), i0, fn);
	}
}

static void
seljmp(Blk *b, Fn *fn)
{
	if (b->jmp.type == Jjnz)
		fixarg(&b->jmp.arg, Kw, 0, fn);
}

void
artisa_isel(Fn *fn)
{
	Blk *b, **sb;
	Ins *i;
	Phi *p;
	uint n;
	int al;
	int64_t sz;

	/* assign slots to constant-size allocs, same 4-byte accounting as
	 * rv64; the emitter spaces those 4-byte slots 8 bytes apart so that
	 * every access is 8-aligned. */
	b = fn->start;
	for (al=Oalloc, n=4; al<=Oalloc1; al++, n*=2)
		for (i=b->ins; i<&b->ins[b->nins]; i++)
			if (i->op == al) {
				if (rtype(i->arg[0]) != RCon)
					break;
				sz = fn->con[i->arg[0].val].bits.i;
				if (sz < 0 || sz >= INT_MAX-15)
					err("invalid alloc size %"PRId64, sz);
				sz = (sz + n-1) & -n;
				sz /= 4;
				if (sz > INT_MAX - fn->slot)
					die("alloc too large");
				fn->tmp[i->to.val].slot = fn->slot;
				fn->slot += sz;
				*i = (Ins){.op = Onop};
			}

	for (b=fn->start; b; b=b->link) {
		curi = &insb[NIns];
		for (sb=(Blk*[3]){b->s1, b->s2, 0}; *sb; sb++)
			for (p=(*sb)->phi; p; p=p->link) {
				for (n=0; p->blk[n] != b; n++)
					assert(n+1 < p->narg);
				fixarg(&p->arg[n], p->cls, 0, fn);
			}
		seljmp(b, fn);
		for (i=&b->ins[b->nins]; i!=b->ins;)
			sel(*--i, fn);
		idup(b, curi, &insb[NIns]-curi);
	}

	if (debug['I']) {
		fprintf(stderr, "\n> After instruction selection:\n");
		printfn(fn, stderr);
	}
}
