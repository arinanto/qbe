#include "all.h"

/* ArtISA emission: assembly text for `artvm asm`, not ELF.
 *
 * Two-address. `add rd, rs` is `rd += rs`, so a three-address QBE instruction
 * needs a `mov` first when the destination is not already the first source.
 * That conversion lives here, in one place, rather than in isel.
 *
 * Frame layout. r31 is the stack pointer and it points at the top *occupied*
 * slot, so a frame grows down. After the prologue:
 *
 *     entry r31 = S
 *     [S-8]                 saved LR                     (wlr [r31,#-8]!)
 *     r31 = S-8-fsz
 *     [r31 + 8*k]           saved callee-save registers  (8 bytes each)
 *     [r31 + 8*ncs + 8*s]   local or spill slot s        (8 bytes each)
 *
 * Everything is addressed from r31 with a constant offset, so r31 is the frame
 * pointer and is only moved in the prologue and epilogue. QBE counts slots in
 * 4-byte units; each is given 8 bytes here so that every access is 8-aligned,
 * because the ISA traps a misaligned 8-byte access and nothing else pads for
 * us. Frame offsets past the memory operand's 12-bit window go through a
 * computed base in the scratch register.
 *
 * The scratch registers are r28 (RSCR) and f31 (FRSCRN), the two registers
 * the allocator cannot hand out. They are never live across a call and never
 * hold a value the register allocator knows about, so `mul`/`div` and the
 * two-address float ops can use them as staging space.
 */

/* A register reference is an enum value offset by the bank's base: R0 is
 * RXX+1 for integers and F0 follows R31 for floats. The number ArtISA calls
 * the register is the difference, so every print goes through ARN/FRN.
 */
#define ARN(r) ((r) - T.gpr0)
#define FRN(r) ((r) - T.fpr0)
#define SRN ARN(RSCR) /* the integer scratch, as an ArtISA register number */
#define FRSCRN 31     /* f31: the float scratch, outside the enum */
#define SPN ARN(R31)  /* the stack pointer, ditto */
#define DBN ARN(R29)  /* the data base, ditto */

/* Writable data marker, appended by cproc to the symbol name (see VALUE_RAM
 * there). A reference is emitted before the datum's section is known -- the
 * frontend writes `function f() { load $g }` before `data $g` -- so the name
 * is the only thing available at that point that says where `g` lives. */
#define RAMSUF ".ram"

typedef struct E E;

static void emitheader(FILE *f);

struct E {
	FILE *f;
	Fn *fn;
	int slotbase; /* 8 * number of saved callee-save registers */
	int fsz;      /* total frame size */
};

/* QBE symbol names are C identifiers plus dots (`.Lstring.1`, `.Lbb2`), but
 * customasm reads a leading dot as a *nested* label: it needs a parent symbol
 * and allows only one dot, so `.Lstring.1` is two syntax errors. Map `.` to
 * `_`, which is the only rewrite, so every plain C identifier -- including the
 * hand-written runtime's `print_int`, `putchar`, `__start` -- comes through
 * unchanged.
 *
 * The mapping is not injective: `_Lstring_1` and `.Lstring.1` both land on
 * `_Lstring_1`. Two symbols that collide are a duplicate label, which customasm
 * rejects, so the failure is loud rather than a silent aliasing. Namespacing
 * the per-translation-unit `.L` labels is the real fix (FUTURE.md 4). */
static char *
symname(char *s, char *buf, size_t n)
{
	size_t i;

	if (s[0] == '"')
		die("artisa: quoted symbol names are not supported: %s", s);
	for (i=0; s[i]; i++) {
		if (i + 1 >= n)
			die("artisa: symbol name too long: %s", s);
		buf[i] = s[i] == '.' ? '_' : s[i];
	}
	buf[i] = 0;
	return buf;
}

/* Is this a writable datum? The marker is appended by cproc; see RAMSUF. */
static int
isram(char *s)
{
	size_t n, m;

	n = strlen(s);
	m = strlen(RAMSUF);
	return n >= m && strcmp(s + n - m, RAMSUF) == 0;
}

static void
emitaddr(Con *c, int rd, FILE *f)
{
	char nm[256], buf[512], *s;
	int64_t off;

	assert(c->type == CAddr);
	s = str(c->sym.id);
	off = c->bits.i;
	assert(off >= 0);
	/* writable data is addressed from the r29 base, so the offset is the
	 * datum's distance from the start of the RAM blob -- a delta between two
	 * ROM labels, which the assembler computes. */
	if (isram(s)) {
		s = symname(s, nm, sizeof nm);
		fprintf(f, "\tmov r%d, r%d\n", rd, DBN);
		if (off)
			fprintf(f, "\taddi r%d, #(%s%+"PRId64" - __data_start)\n",
				rd, s, off);
		else
			fprintf(f, "\taddi r%d, #(%s - __data_start)\n", rd, s);
		return;
	}
	s = symname(s, nm, sizeof nm);
	if (off)
		snprintf(buf, sizeof buf, "%s%+"PRId64, s, off);
	else
		snprintf(buf, sizeof buf, "%s", s);
	/* Absolute, three words. A label is a ROM offset and the image is loaded
	 * at ROM offset 0, so an address needs no base register and no
	 * PC-relative window: `ldi` takes the offset above the low byte, `shli`
	 * puts it back and `addi` supplies the low byte. That reaches all 64 MiB
	 * of ROM, because (64 MiB >> 8) = 262,143 is exactly the positive limit
	 * of the 19-bit immediate.
	 *
	 * The `addi` is not optional: the emitter knows the constant offset but
	 * not where the symbol lands, so the low byte is unknown until assembly.
	 *
	 * `lpc` would be one word, but its window is a *signed* delta and the
	 * ruleset masks the immediate instead of checking it: a delta between
	 * 256 KiB and 512 KiB assembles and decodes as a negative, i.e. a wrong
	 * address with no diagnostic. The emitter cannot choose per reference
	 * (it does not know the layout), so the always-correct form wins over the
	 * usually-correct one. It also removes the old 256 KiB limit on the image
	 * itself, which `ldi #label` used to impose. */
	fprintf(f, "\tldi r%d, #((%s) >> 8)\n", rd, buf);
	fprintf(f, "\tshli r%d, #8\n", rd);
	fprintf(f, "\taddi r%d, #((%s) & 0xff)\n", rd, buf);
}

/* Data emission for `artvm asm`, which is not GAS: `#d8`/`#d64` instead of
 * `.byte`/`.quad`, big-endian directives that need `$le`, and `#align` counted
 * in bits rather than bytes.
 *
 * Placement follows the section the frontend asked for: `.rodata` (and no
 * section at all, which is what hand-written IL gets) is emitted in place, in
 * ROM; `.data` is writable and goes to the `r29` data area, so it is buffered
 * and emitted as one contiguous blob at the end of the file (emitfin).
 *
 * Contiguity is what makes the offsets work: a datum's r29 offset is its
 * distance from the blob's start, so a `.rodata` block interleaved in IL order
 * would sit inside that distance and shift every writable datum after it. */
static FILE *ramf;
static int inram;

/* qbe keeps a string token's quotes, so `lnk->sec` is `".data"` with them */
static int
seceq(char *sec, char *name)
{
	size_t n;

	if (sec[0] != '"')
		return 0;
	n = strlen(name);
	return strncmp(sec + 1, name, n) == 0 && sec[n + 1] == '"'
		&& sec[n + 2] == 0;
}

static int
isramsec(Lnk *l)
{
	return l->sec && seceq(l->sec, ".data");
}

void
artisa_emitdat(Dat *d, FILE *f)
{
	static char *dir[] = {
		[DB] = "#d8", [DH] = "#d16", [DW] = "#d32", [DL] = "#d64",
	};
	int64_t n, v, mask;
	char nm[256];
	int k, i;
	FILE *out;

	if (d->type == DStart) {
		inram = isramsec(d->lnk);
		if (inram && !ramf && !(ramf = tmpfile()))
			die("artisa: cannot create the data buffer");
	}
	out = inram ? ramf : f;

	switch (d->type) {
	case DStart:
		emitheader(f);
		if (d->lnk->common)
			die("artisa: common data is not supported");
		if (d->lnk->thread)
			die("artisa: thread-local data is not supported");
		if (d->lnk->sec && !inram && !seceq(d->lnk->sec, ".rodata"))
			die("artisa: unsupported section %s", d->lnk->sec);
		if (d->lnk->align > 1)
			fprintf(out, "#align %d\n", d->lnk->align * 8);
		fprintf(out, "%s:\n", symname(d->name, nm, sizeof nm));
		break;
	case DEnd:
		inram = 0;
		break;
	case DZ:
		/* no fill directive, so zero bytes in runs */
		for (n = d->u.num; n > 0; n -= k) {
			k = n > 32 ? 32 : n;
			fputs("\t#d8 0", out);
			for (i = 1; i < k; i++)
				fputs(", 0", out);
			fputc('\n', out);
		}
		break;
	default:
		if (d->isstr) {
			if (d->type != DB)
				err("strings only supported for 'b' currently");
			fprintf(out, "\t#d %s\n", d->u.str);
			break;
		}
		/* the width suffix is what lets $le resolve towards a fixed size */
		k = 8 << (d->type - DB);
		if (d->isref)
			/* A pointer to writable data is the r29 base plus the
			 * datum's distance from the blob start. Both halves are
			 * constants of the image (crt0 sets r29 to a fixed
			 * address), so this needs no start-up relocation. */
			if (isram(d->u.ref.name))
				fprintf(out, "\t%s $le((0x0100000000010000 + (%s%+"PRId64" - __data_start))`%d)\n",
					dir[d->type],
					symname(d->u.ref.name, nm, sizeof nm),
					d->u.ref.off, k);
			else
				fprintf(out, "\t%s $le((%s%+"PRId64")`%d)\n",
					dir[d->type],
					symname(d->u.ref.name, nm, sizeof nm),
					d->u.ref.off, k);
		else {
			v = d->u.num;
			/* truncate to the datum's width and keep it signed, so that
			 * -1 comes out as -1 rather than 18446744073709551615 */
			if (k < 64) {
				mask = ((int64_t)1 << k) - 1;
				v &= mask;
				if (v >> (k - 1) & 1)
					v -= mask + 1;
			}
			fprintf(out, "\t%s $le(%"PRId64"`%d)\n",
				dir[d->type], v, k);
		}
		break;
	}
}

static int
nbits(uint64_t u)
{
	int n;

	for (n=0; u; u>>=1)
		n++;
	return n;
}

/* rd = u as a chain of ldi / shli / ori.
 *
 * Every immediate is kept in 0..0x3FFFF. The field is a *signed* 19-bit value
 * that is sign-extended, so a chunk with bit 18 set would OR in all the high
 * bits rather than the 19 low ones; 18 bits per chunk avoids that edge. The
 * top chunk is whatever is left (<= 18 bits) and is always positive.
 */
static void
ldbits(uint64_t u, int rd, FILE *f)
{
	uint64_t c;
	int nb, m, j, sh;

	assert(u != 0);
	nb = nbits(u);
	m = (nb + 17) / 18;
	sh = 0;
	for (j=m-1; j>=0; j--) {
		c = (u >> (18*j)) & 0x3FFFF;
		if (j == m-1) {
			fprintf(f, "\tldi r%d, #%"PRIu64"\n", rd, c);
			continue;
		}
		sh += 18;
		if (c != 0 || j == 0) {
			fprintf(f, "\tshli r%d, #%d\n", rd, sh);
			sh = 0;
			if (c != 0)
				fprintf(f, "\tori r%d, #%"PRIu64"\n", rd, c);
		}
	}
}

/* Bit pattern of a floating-point constant, independently of which union
 * member QBE happened to write. */
static uint64_t
fbits(Con *c)
{
	uint64_t u;
	double d;
	float s;
	uint32_t w;

	if (c->flt == 2) {
		d = c->bits.d;
		memcpy(&u, &d, sizeof u);
		return u;
	}
	if (c->flt == 1) {
		s = c->bits.s;
		memcpy(&w, &s, sizeof w);
		return w;
	}
	return (uint64_t)c->bits.i;
}

/* rnum = constant. For integer classes rnum is an r-bank number and Kw
 * constants are the sign extension of their low 32 bits, which is the
 * representation the rest of the backend assumes. For Kd it is an f-bank
 * number: the ISA has no float immediate, so the bits are built in the GP
 * scratch and moved across with fmbrf (bit-transparent).
 */
static void
ldcon(Con *c, int k, int rnum, E *e)
{
	int32_t w;
	uint64_t u;
	int64_t v;

	if (KBASE(k) == 1) {
		if (k != Kd)
			die("artisa: single-precision floating point is not supported");
		if (c->type != CBits)
			die("artisa: floating point address constant");
		u = fbits(c);
		if (u == 0)
			fprintf(e->f, "\tzero r%d\n", SRN);
		else
			ldbits(u, SRN, e->f);
		fprintf(e->f, "\tfmbrf f%d, r%d\n", rnum, SRN);
		return;
	}
	if (c->type == CAddr) {
		emitaddr(c, rnum, e->f);
		return;
	}
	assert(c->type == CBits);
	if (k == Kw) {
		w = (int32_t)c->bits.i;
		if (w >= -262144 && w < 262144) {
			fprintf(e->f, "\tldi r%d, #%"PRId32"\n", rnum, w);
			return;
		}
		/* build the 32-bit pattern zero-extended, then sign-extend */
		ldbits((uint32_t)w, rnum, e->f);
		fprintf(e->f, "\tsxtw r%d\n", rnum);
		return;
	}
	v = c->bits.i;
	if (v >= -262144 && v < 262144) {
		fprintf(e->f, "\tldi r%d, #%"PRId64"\n", rnum, v);
		return;
	}
	u = (uint64_t)v;
	ldbits(u, rnum, e->f);
}

static void
movreg(int to, int from, FILE *f)
{
	if (to != from)
		fprintf(f, "\tmov r%d, r%d\n", to, from);
}

static void
fmovreg(int to, int from, FILE *f)
{
	if (to != from)
		fprintf(f, "\tfmov f%d, f%d\n", to, from);
}

/* Two-address setup for a non-commutative binary operation: the destination
 * has to hold the first operand, and QBE is free to have put a *dying* second
 * operand in the destination register. Copying the first operand in would then
 * destroy the second, so stage it in the scratch first. Returns the register
 * that now holds the second operand.
 */
static int
stage2(int to, int a0, int a1, FILE *f)
{
	if (to == a1 && to != a0) {
		fprintf(f, "\tmov r%d, r%d\n", SRN, a1);
		movreg(to, a0, f);
		return SRN;
	}
	movreg(to, a0, f);
	return a1;
}

/* The same for the float bank, staging a dying second operand in f31. */
static int
stage2f(int to, int a0, int a1, FILE *f)
{
	if (to == a1 && to != a0) {
		fprintf(f, "\tfmov f%d, f%d\n", FRSCRN, a1);
		fmovreg(to, a0, f);
		return FRSCRN;
	}
	fmovreg(to, a0, f);
	return a1;
}

static void
prmem(int base, int off, FILE *f)
{
	if (off)
		fprintf(f, "[r%d, #%d]", base, off);
	else
		fprintf(f, "[r%d]", base);
}

/* Print the address part of a memory operand and return the register it is
 * relative to, with *poff as the constant byte offset. A base that has to be
 * computed goes into the scratch register.
 */
static int
memop(Ref r, E *e, int *poff)
{
	Mem *m;
	Con *c;
	int b, o;

	switch (rtype(r)) {
	case RSlot:
		o = e->slotbase + 8*rsval(r);
		if (o <= 2047) {
			*poff = o;
			return SPN;
		}
		fprintf(e->f,
			"\tmov r%d, r%d\n"
			"\taddi r%d, #%d\n",
			SRN, SPN, SRN, o);
		*poff = 0;
		return SRN;
	case RTmp:
		*poff = 0;
		return ARN(r.val);
	case RCon:
		c = &e->fn->con[r.val];
		if (c->type != CAddr)
			die("artisa: constant memory address");
		emitaddr(c, SRN, e->f);
		*poff = 0;
		return SRN;
	case RMem:
		break;
	default:
		die("artisa: unsupported memory operand");
	}

	m = &e->fn->mem[r.val];
	if (!req(m->index, R))
		die("artisa: scaled memory operands are not supported");
	o = 0;
	if (rtype(m->base) == RTmp) {
		b = ARN(m->base.val);
		if (m->offset.type != CUndef) {
			assert(m->offset.type == CBits);
			o = m->offset.bits.i;
		}
	} else if (req(m->base, R)) {
		/* the offset carries the whole address */
		if (m->offset.type != CAddr)
			die("artisa: unsupported memory operand");
		emitaddr(&m->offset, SRN, e->f);
		b = SRN;
	} else if (rtype(m->base) == RCon) {
		c = &e->fn->con[m->base.val];
		if (c->type != CAddr)
			die("artisa: unsupported memory operand");
		emitaddr(c, SRN, e->f);
		b = SRN;
		if (m->offset.type != CUndef) {
			assert(m->offset.type == CBits);
			o = m->offset.bits.i;
		}
	} else
		die("artisa: unsupported memory operand");

	if (o >= -2048 && o <= 2047) {
		*poff = o;
		return b;
	}
	/* past the 12-bit window: fold the offset into the base register */
	movreg(SRN, b, e->f);
	fprintf(e->f, "\taddi r%d, #%d\n", SRN, o);
	*poff = 0;
	return SRN;
}

static char *
aluname(int op)
{
	switch (op) {
	case Oadd: return "add";
	case Osub: return "sub";
	case Oand: return "and";
	case Oor:  return "or";
	case Oxor: return "xor";
	}
	die("artisa: not an ALU operation");
	return 0;
}

static char *
ldname(int op, int k)
{
	switch (op) {
	case Oloadsb: return "rmbs";
	case Oloadub: return "rmb";
	case Oloadsh: return "rmhs";
	case Oloaduh: return "rmh";
	case Oloadsw: return "rmws";
	case Oloaduw: return "rmw";
	case Oload:   return k == Kw ? "rmws" : k == Kd ? "rmf" : "rmd";
	}
	die("artisa: not a load");
	return 0;
}

static void
emitins(Ins *i, E *e)
{
	FILE *f = e->f;
	char nm[256];
	int to, a0, a1, b, o, k;
	Con *c;

	k = i->cls;
	if (k == Ks)
		die("artisa: single-precision floating point is not supported (%s)",
			optab[i->op].name);
	to = ARN(i->to.val);
	a0 = ARN(i->arg[0].val);
	a1 = ARN(i->arg[1].val);

	switch (i->op) {
	default:
		die("artisa: cannot emit %s(%c)", optab[i->op].name, "wlsd"[k]);

	case Onop:
		return;

	case Oadd:
	case Oand:
	case Oor:
	case Oxor:
	case Osub: {
		int commutes = i->op != Osub;

		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		if (KBASE(k) == 1) {
			int t, x, y;

			if (i->op != Oadd && i->op != Osub)
				die("artisa: bitwise operation on a float");
			t = FRN(i->to.val);
			x = FRN(i->arg[0].val);
			y = FRN(i->arg[1].val);
			y = stage2f(t, x, y, f);
			fprintf(f, "\t%s f%d, f%d\n",
				i->op == Oadd ? "fadd" : "fsub", t, y);
			return;
		}
		if (to == a1 && to != a0 && commutes) {
			/* add/and/or/xor can take the operands the other way
			 * round, which needs no extra instruction */
			int t = a0;
			a0 = a1;
			a1 = t;
		}
		if (!commutes && to == a1 && to != a0) {
			fprintf(f, "\tmov r%d, r%d\n", SRN, a1);
			movreg(to, a0, f);
			a1 = SRN;
		} else
			movreg(to, a0, f);
		fprintf(f, "\t%s r%d, r%d\n", aluname(i->op), to, a1);
		if (k == Kw && (i->op == Oadd || i->op == Osub))
			fprintf(f, "\tsxtw r%d\n", to);
		return;
	}

	case Omul:
		/* rd is the multiplicand and rs2 receives the high half, so the
		 * scratch takes the half this backend does not want -- and also
		 * the factor when it sits in the destination register */
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		if (KBASE(k) == 1) {
			int t, x, y;

			t = FRN(i->to.val);
			x = FRN(i->arg[0].val);
			y = FRN(i->arg[1].val);
			y = stage2f(t, x, y, f);
			fprintf(f, "\tfmul f%d, f%d\n", t, y);
			return;
		}
		a1 = stage2(to, a0, a1, f);
		fprintf(f, "\tmul r%d, r%d, r%d\n", to, a1, SRN);
		if (k == Kw)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Odiv:
		/* rs1 is read and rs2 written, so the scratch can stand in for
		 * either without disturbing anything else */
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		if (KBASE(k) == 1) {
			int t, x, y;

			t = FRN(i->to.val);
			x = FRN(i->arg[0].val);
			y = FRN(i->arg[1].val);
			y = stage2f(t, x, y, f);
			fprintf(f, "\tfdiv f%d, f%d\n", t, y);
			return;
		}
		a1 = stage2(to, a0, a1, f);
		fprintf(f, "\tdivs r%d, r%d, r%d\n", to, a1, SRN);
		/* the one case where the i64 quotient leaves the 32-bit range:
		 * INT32_MIN / -1, undefined in C but defined by the IL's
		 * truncation, and it must not break the sign extension */
		if (k == Kw)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Orem:
		/* rs2 written last, so naming the destination twice leaves the
		 * remainder in it instead of the quotient */
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		a1 = stage2(to, a0, a1, f);
		fprintf(f, "\tdivs r%d, r%d, r%d\n", to, a1, to);
		return;

	case Oudiv:
	case Ourem:
		/* unsigned division reads the operands as u64, so a w operand
		 * has to be zero-extended out of its sign-extended form first */
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		/* the divisor is staged first: the dividend copy into the
		 * destination may overwrite it */
		if (k == Kw) {
			fprintf(f, "\tmov r%d, r%d\n\tuxtw r%d\n", SRN, a1, SRN);
			movreg(to, a0, f);
			fprintf(f, "\tuxtw r%d\n", to);
		} else {
			fprintf(f, "\tmov r%d, r%d\n", SRN, a1);
			movreg(to, a0, f);
		}
		if (i->op == Oudiv)
			fprintf(f, "\tdiv r%d, r%d, r%d\n", to, SRN, SRN);
		else
			fprintf(f, "\tdiv r%d, r%d, r%d\n", to, SRN, to);
		if (k == Kw)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Oshl:
	case Oshr:
	case Osar:
		/* a count above 63 traps, and QBE says the amount is taken
		 * modulo the width of the type: mask it (31 for w, 63 for l) */
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		fprintf(f, "\tmov r%d, r%d\n", SRN, a1);
		fprintf(f, "\tandi r%d, #%d\n", SRN, k == Kw ? 31 : 63);
		movreg(to, a0, f);
		/* a logical right shift of a w value must not pull in the
		 * sign bits that the 64-bit register repeats above bit 31, so
		 * the operand is zero-extended first and re-signed afterwards */
		if (k == Kw && i->op == Oshr)
			fprintf(f, "\tuxtw r%d\n", to);
		fprintf(f, "\t%s r%d, r%d\n",
			i->op == Oshl ? "shl" : i->op == Oshr ? "shr" : "shrs",
			to, SRN);
		/* shrs keeps the sign bit, so it preserves sign extension */
		if (k == Kw && i->op != Osar)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Oneg:
		/* Float negation is lowered to a bit flip in isel. Integer
		 * negation is 0 - x, which needs no separate instruction. */
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]));
		fprintf(f, "\tzero r%d\n\tsub r%d, r%d\n", SRN, SRN, a0);
		movreg(to, SRN, f);
		if (k == Kw)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Oreqz:
	case Ornez:
		/* to = (x == 0): x and -x always have the top bit set together
		 * unless x is 0, so (x | -x) >> 63 is "nonzero".
		 *
		 * `to` is the destination, so the operand has to be in some other
		 * register: a0 when the two differ, and SRN (copied) when they do
		 * not. Using `to` itself as the operand here zeroed `to` first and
		 * then computed `to - to`, which is always 0 -- i.e. every ``x == 0``
		 * whose operand was not already in `to` came out true. */
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]));
		b = (a0 == to) ? SRN : a0;
		if (b == SRN)
			fprintf(f, "\tmov r%d, r%d\n", SRN, a0);
		fprintf(f,
			"\tzero r%d\n"
			"\tsub r%d, r%d\n"
			"\tor r%d, r%d\n"
			"\tshrsi r%d, #63\n",
			to, to, b, to, b, to);
		if (i->op == Oreqz)
			fprintf(f, "\txori r%d, #1\n", to);
		/* shrsi leaves 0 or -1, and a caller is allowed to use the value
		 * as a value (store it, add it, return it), not only to branch on
		 * it -- so mask to 0/1 rather than leaving a truthy -1. Without
		 * this, `x =w ceqw 3, 4` yields 0 but `ceqw 3, 3` yields 1 and
		 * `cnew` of equal operands yields -2. */
		fprintf(f, "\tandi r%d, #1\n", to);
		return;

	case Ocsltl:
	case Ocultl:
		/* cmp/cmps write -1/0/+1 into a third register: keep the sign
		 * and then make it 0/1 */
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		fprintf(f, "\t%s r%d, r%d, r%d\n",
			i->op == Ocsltl ? "cmps" : "cmp", to, a0, a1);
		fprintf(f, "\tshrsi r%d, #63\n", to);
		fprintf(f, "\tandi r%d, #1\n", to);
		return;

	case Oextsw:
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]));
		movreg(to, a0, f);
		fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Oextuw:
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]));
		movreg(to, a0, f);
		fprintf(f, "\tuxtw r%d\n", to);
		return;

	case Oextsb:
	case Oextub:
	case Oextsh:
	case Oextuh:
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]));
		movreg(to, a0, f);
		fprintf(f, "\tshli r%d, #%d\n", to, i->op <= Oextub ? 56 : 48);
		fprintf(f, "\t%s r%d, #%d\n",
			i->op == Oextsb || i->op == Oextsh ? "shrsi" : "shri",
			to, i->op <= Oextub ? 56 : 48);
		return;

	case Oload:
	case Oloadsb:
	case Oloadub:
	case Oloadsh:
	case Oloaduh:
	case Oloadsw:
	case Oloaduw:
		if (k == Kd) {
			assert(i->op == Oload);
			assert(isreg(i->to));
			b = memop(i->arg[0], e, &o);
			fprintf(f, "\trmf f%d, ", FRN(i->to.val));
			prmem(b, o, f);
			fputc('\n', f);
			return;
		}
		assert(KBASE(k) == 0);
		b = memop(i->arg[0], e, &o);
		fprintf(f, "\t%s r%d, ", ldname(i->op, k), to);
		prmem(b, o, f);
		fputc('\n', f);
		if (i->op == Oloaduw && k == Kw)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Ostores:
		die("artisa: single-precision floating point is not supported");

	case Ostored:
		assert(isreg(i->arg[0]));
		b = memop(i->arg[1], e, &o);
		fprintf(f, "\twmf f%d, ", FRN(i->arg[0].val));
		prmem(b, o, f);
		fputc('\n', f);
		return;

	case Ostoreb:
	case Ostoreh:
	case Ostorew:
	case Ostorel:
		assert(isreg(i->arg[0]));
		b = memop(i->arg[1], e, &o);
		fprintf(f, "\t%s r%d, ",
			i->op == Ostoreb ? "wmb" :
			i->op == Ostoreh ? "wmh" :
			i->op == Ostorew ? "wmw" : "wmd", a0);
		prmem(b, o, f);
		fputc('\n', f);
		return;

	case Ocopy:
		if (req(i->to, i->arg[0]) || req(i->to, R) || req(i->arg[0], R))
			return;
		if (KBASE(k) == 1) {
			int fto, fa0;

			assert(k == Kd);
			switch (rtype(i->to)) {
			case RSlot:
				/* a store into the frame; stage in f31 when the
				 * source is not already in a float register */
				switch (rtype(i->arg[0])) {
				case RCon:
					ldcon(&e->fn->con[i->arg[0].val], k, FRSCRN, e);
					break;
				case RSlot:
				case RMem:
					b = memop(i->arg[0], e, &o);
					fprintf(f, "\trmf f%d, ", FRSCRN);
					prmem(b, o, f);
					fputc('\n', f);
					break;
				case RTmp:
					assert(isreg(i->arg[0]));
					fa0 = FRN(i->arg[0].val);
					b = memop(i->to, e, &o);
					fprintf(f, "\twmf f%d, ", fa0);
					prmem(b, o, f);
					fputc('\n', f);
					return;
				default:
					die("artisa: unsupported copy source");
				}
				b = memop(i->to, e, &o);
				fprintf(f, "\twmf f%d, ", FRSCRN);
				prmem(b, o, f);
				fputc('\n', f);
				return;
			case RTmp:
				assert(isreg(i->to));
				fto = FRN(i->to.val);
				switch (rtype(i->arg[0])) {
				case RCon:
					ldcon(&e->fn->con[i->arg[0].val], k, fto, e);
					return;
				case RSlot:
				case RMem:
					b = memop(i->arg[0], e, &o);
					fprintf(f, "\trmf f%d, ", fto);
					prmem(b, o, f);
					fputc('\n', f);
					return;
				case RTmp:
					assert(isreg(i->arg[0]));
					fa0 = FRN(i->arg[0].val);
					fmovreg(fto, fa0, f);
					return;
				default:
					die("artisa: unsupported copy source");
				}
			default:
				die("artisa: unsupported copy destination");
			}
		}
		assert(KBASE(k) == 0);
		switch (rtype(i->to)) {
		case RSlot:
			/* a store into the frame */
			switch (rtype(i->arg[0])) {
			case RCon:
				ldcon(&e->fn->con[i->arg[0].val], k, SRN, e);
				a0 = SRN;
				break;
			case RSlot:
				b = memop(i->arg[0], e, &o);
				fprintf(f, "\t%s r%d, ", ldname(Oload, k), SRN);
				prmem(b, o, f);
				fputc('\n', f);
				a0 = SRN;
				break;
			case RTmp:
				break;
			default:
				die("artisa: unsupported copy source");
			}
			b = memop(i->to, e, &o);
			fprintf(f, "\t%s r%d, ", k == Kw ? "wmw" : "wmd", a0);
			prmem(b, o, f);
			fputc('\n', f);
			return;
		case RTmp:
			switch (rtype(i->arg[0])) {
			case RCon:
				ldcon(&e->fn->con[i->arg[0].val], k, to, e);
				return;
			case RSlot:
			case RMem:
				b = memop(i->arg[0], e, &o);
				fprintf(f, "\t%s r%d, ", ldname(Oload, k), to);
				prmem(b, o, f);
				fputc('\n', f);
				return;
			case RTmp:
				movreg(to, a0, f);
				return;
			default:
				die("artisa: unsupported copy source");
			}
		default:
			die("artisa: unsupported copy destination");
		}

	case Oaddr:
		switch (rtype(i->arg[0])) {
		case RCon:
			c = &e->fn->con[i->arg[0].val];
			assert(c->type == CAddr);
			emitaddr(c, to, f);
			return;
		case RSlot:
		case RMem:
			b = memop(i->arg[0], e, &o);
			movreg(to, b, f);
			if (o)
				fprintf(f, "\taddi r%d, #%d\n", to, o);
			return;
		default:
			die("artisa: unsupported address operand");
		}

	case Ocall:
		switch (rtype(i->arg[0])) {
		case RCon:
			c = &e->fn->con[i->arg[0].val];
			if (c->type != CAddr || c->bits.i)
				die("artisa: invalid call target");
			fprintf(f, "\tjlw %s\n",
				symname(str(c->sym.id), nm, sizeof nm));
			return;
		case RTmp:
			fprintf(f, "\tjlr r%d\n", a0);
			return;
		default:
			die("artisa: invalid call target");
		}

	case Oswap:
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		if (KBASE(k) == 1) {
			int x, y;

			assert(k == Kd);
			x = FRN(i->arg[0].val);
			y = FRN(i->arg[1].val);
			fprintf(f,
				"\tfmov f%d, f%d\n"
				"\tfmov f%d, f%d\n"
				"\tfmov f%d, f%d\n",
				FRSCRN, x, x, y, y, FRSCRN);
			return;
		}
		fprintf(f,
			"\tmov r%d, r%d\n"
			"\tmov r%d, r%d\n"
			"\tmov r%d, r%d\n",
			SRN, a0, a0, a1, a1, SRN);
		return;

	case Ocast:
		if (k == Kd) {
			assert(isreg(i->to) && isreg(i->arg[0]));
			fprintf(f, "\tfmbrf f%d, r%d\n",
				FRN(i->to.val), ARN(i->arg[0].val));
			return;
		}
		if (k == Kl) {
			assert(isreg(i->to) && isreg(i->arg[0]));
			fprintf(f, "\tfmbfr r%d, f%d\n",
				ARN(i->to.val), FRN(i->arg[0].val));
			return;
		}
		die("artisa: single-precision floating point is not supported");

	case Oexts:
	case Ostosi:
	case Ostoui:
		die("artisa: single-precision floating point is not supported");

	case Odtosi:
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]));
		fprintf(f, "\tfcdls r%d, f%d\n", to, FRN(i->arg[0].val));
		if (k == Kw)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Odtoui:
		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]));
		fprintf(f, "\tfcdl r%d, f%d\n", to, FRN(i->arg[0].val));
		if (k == Kw)
			fprintf(f, "\tsxtw r%d\n", to);
		return;

	case Oswtof:
		assert(k == Kd);
		assert(isreg(i->arg[0]));
		fprintf(f, "\tfclsd f%d, r%d\n",
			FRN(i->to.val), ARN(i->arg[0].val));
		return;

	case Ouwtof:
		assert(k == Kd);
		assert(isreg(i->arg[0]));
		fprintf(f, "\tmov r%d, r%d\n\tuxtw r%d\n",
			SRN, ARN(i->arg[0].val), SRN);
		fprintf(f, "\tfcld f%d, r%d\n", FRN(i->to.val), SRN);
		return;

	case Osltof:
		assert(k == Kd);
		assert(isreg(i->arg[0]));
		fprintf(f, "\tfclsd f%d, r%d\n",
			FRN(i->to.val), ARN(i->arg[0].val));
		return;

	case Oultof:
		assert(k == Kd);
		assert(isreg(i->arg[0]));
		fprintf(f, "\tfcld f%d, r%d\n",
			FRN(i->to.val), ARN(i->arg[0].val));
		return;

	case Oceqs:
	case Ocges:
	case Ocgts:
	case Ocles:
	case Oclts:
	case Ocnes:
	case Ocos:
	case Ocuos:
		die("artisa: single-precision floating point is not supported");

	case Oceqd:
	case Ocged:
	case Ocgtd:
	case Ocled:
	case Ocltd:
	case Ocned:
	case Ocod:
	case Ocuod: {
		int fa, fb;

		assert(KBASE(k) == 0);
		assert(isreg(i->arg[0]) && isreg(i->arg[1]));
		fa = FRN(i->arg[0].val);
		fb = FRN(i->arg[1].val);
		switch (i->op) {
		case Oceqd:
			fprintf(f, "\tfeq r%d, f%d, f%d\n", to, fa, fb);
			break;
		case Ocned:
			fprintf(f, "\tfeq r%d, f%d, f%d\n\txori r%d, #1\n",
				to, fa, fb, to);
			break;
		case Ocltd:
			fprintf(f, "\tflt r%d, f%d, f%d\n", to, fa, fb);
			break;
		case Ocgtd:
			fprintf(f, "\tflt r%d, f%d, f%d\n", to, fb, fa);
			break;
		case Ocled:
			fprintf(f, "\tfle r%d, f%d, f%d\n", to, fa, fb);
			break;
		case Ocged:
			fprintf(f, "\tfle r%d, f%d, f%d\n", to, fb, fa);
			break;
		case Ocod:
			fprintf(f,
				"\tfeq r%d, f%d, f%d\n"
				"\tfeq r%d, f%d, f%d\n"
				"\tand r%d, r%d\n",
				to, fa, fa, SRN, fb, fb, to, SRN);
			break;
		case Ocuod:
			fprintf(f,
				"\tfeq r%d, f%d, f%d\n"
				"\tfeq r%d, f%d, f%d\n"
				"\tand r%d, r%d\n"
				"\txori r%d, #1\n",
				to, fa, fa, SRN, fb, fb, to, SRN, to);
			break;
		}
		return;
	}

	case Osalloc:
		die("artisa: dynamic stack allocation is not supported");
	}
}

/* The ruleset include goes above everything, and a data block can be the first
 * thing in the file, so both emitters call this rather than each printing its
 * own. */
static void
emitheader(FILE *f)
{
	static int done;

	if (done)
		return;
	fputs("#include \"artisa.ruleset.asm\"\n\n", f);
	done = 1;
}

void
artisa_emitfn(Fn *fn, FILE *f)
{
	static int id0;
	E e;
	Blk *b;
	Ins *i;
	char nm[256];
	int *pr, ncs, off, lbl, mbase, moff;

	if (fn->dynalloc)
		die("artisa: dynamic stack allocation is not supported (%s)",
			fn->name);
	emitheader(f);

	e.f = f;
	e.fn = fn;
	ncs = 0;
	for (pr=artisa_csave; *pr>=0; pr++)
		if (fn->reg & BIT(*pr))
			ncs++;
	e.slotbase = 8*ncs;
	e.fsz = e.slotbase + 8*fn->slot;
	if (e.fsz > 262143)
		die("artisa: frame of %s is too large (%d bytes)",
			fn->name, e.fsz);

	/* Instructions are 4-byte words and a fetch is a 4-byte read at PC, so a
	 * function must start on a word boundary. Data can be emitted ahead of
	 * the code (a `data` block before the first function) and leaves the
	 * position arbitrary; without this, `jlw` to the function truncates a
	 * misaligned target in integer division and lands mid-word. */
	fputs("#align 32\n", f);
	fprintf(f, "%s:\n", symname(fn->name, nm, sizeof nm));
	fputs("\twlr [r31, #-8]!\n", f);
	if (e.fsz)
		fprintf(f, "\taddi r31, #-%d\n", e.fsz);
	for (pr=artisa_csave, off=0; *pr>=0; pr++)
		if (fn->reg & BIT(*pr)) {
			if (*pr >= F0)
				fprintf(f, "\twmf f%d, [r%d, #%d]\n",
					FRN(*pr), SPN, off);
			else
				fprintf(f, "\twmd r%d, [r%d, #%d]\n",
					ARN(*pr), SPN, off);
			off += 8;
		}

	for (lbl=0, b=fn->start; b; b=b->link) {
		if (lbl || b->npred > 1)
			fprintf(f, "%sbb%d:\n", T.asloc, id0+b->id);
		for (i=b->ins; i!=&b->ins[b->nins]; i++)
			emitins(i, &e);
		lbl = 1;
		switch (b->jmp.type) {
		case Jhlt:
			fputs("\thlt\n", f);
			break;
		case Jret0:
			for (pr=artisa_csave, off=0; *pr>=0; pr++)
				if (fn->reg & BIT(*pr)) {
					if (*pr >= F0)
						fprintf(f, "\trmf f%d, [r%d, #%d]\n",
							FRN(*pr), SPN, off);
					else
						fprintf(f, "\trmd r%d, [r%d, #%d]\n",
							ARN(*pr), SPN, off);
					off += 8;
				}
			if (e.fsz)
				fprintf(f, "\taddi r31, #%d\n", e.fsz);
			fputs("\trlr [r31], #8\n\trtl\n", f);
			break;
		case Jjmp:
			if (b->s1 != b->link)
				fprintf(f, "\tjmp %sbb%d\n",
					T.asloc, id0+b->s1->id);
			else
				lbl = 0;
			break;
		case Jjnz:
			if (rtype(b->jmp.arg) == RSlot) {
				/* spilled: the offset may be past the 12-bit window */
				mbase = memop(b->jmp.arg, &e, &moff);
				fprintf(f, "\trmd r%d, ", SRN);
				prmem(mbase, moff, f);
				fputc('\n', f);
				b->jmp.arg = TMP(RSCR);
			}
			assert(isreg(b->jmp.arg));
			if (b->s2 == b->link) {
				fprintf(f, "\tjnz r%d, %sbb%d\n",
					ARN(b->jmp.arg.val), T.asloc, id0+b->s1->id);
				lbl = 0;
				break;
			}
			if (b->s1 == b->link)
				fprintf(f, "\tjez r%d, %sbb%d\n",
					ARN(b->jmp.arg.val), T.asloc, id0+b->s2->id);
			else {
				fprintf(f, "\tjnz r%d, %sbb%d\n",
					ARN(b->jmp.arg.val), T.asloc, id0+b->s1->id);
				fprintf(f, "\tjmp %sbb%d\n",
					T.asloc, id0+b->s2->id);
			}
			break;
		default:
			die("artisa: unhandled jump %d", b->jmp.type);
		}
	}
	id0 += fn->nblk;
}

/* QBE calls emitfin unconditionally at the end of a translation unit. ArtISA
 * images are not ELF: they are customasm text assembled by `artvm asm`, which
 * places labels and packs the container itself, so there is no section or
 * symbol table to close here.
 */
void
artisa_emitfin(FILE *f)
{
	int c;

	if (ramf) {
		fflush(ramf);
		if (fseek(ramf, 0, SEEK_SET) != 0)
			die("artisa: cannot rewind the data buffer");
	}
	/* Both labels always exist, so crt0 can refer to them even when there is
	 * nothing to copy; the blob is 8-byte padded so the copy can be in words. */
	fputs("#align 64\n__data_start:\n", f);
	if (ramf)
		while ((c = getc(ramf)) != EOF)
			putc(c, f);
	fputs("#align 64\n__data_end:\n", f);
	/* r29-relative addressing adds the offset with a 19-bit immediate */
	fputs("; the r29 offset of a writable datum is a 19-bit immediate\n", f);
	fputs("#assert (__data_end - __data_start) < 262144\n", f);
}
