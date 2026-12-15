#include "all.h"

/* Caller-save, in the order QBE expects: the registers a call may clobber.
 * QBE treats every register in [gpr0, gpr0+ngpr) and [fpr0, fpr0+nfpr) that
 * is not listed here as callee-save, so this list is the whole of the
 * caller/callee split. The caller-save GPRs come first, then the FPRs;
 * nrsave below says how many of each.
 */
int artisa_rsave[] = {
	R0, R1, R2, R3, R4, R5, R6, R7,
	R8, R9, R10, R11, R12, R13, R14, R15,
	F0, F1, F2, F3, F4, F5, F6, F7,
	F8, F9, F10, F11, F12, F13, F14, F15,
	-1
};

/* The complement, for the prologue/epilogue: emit.c walks this and saves
 * whichever ones the function actually uses (fn->reg). r28 is the emitter's
 * integer scratch and r29-r31 are fixed-purpose, so the GPR list stops at
 * r27. The float bank's emitter scratch is f31, outside the enum, so every
 * exposed float register is either caller-save (f0-f15) or callee-save
 * (f16-f30).
 */
int artisa_csave[] = {
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27,
	F16, F17, F18, F19, F20, F21, F22, F23,
	F24, F25, F26, F27, F28, F29, F30,
	-1
};

/* Globally live: the data base, the stdout port and the stack pointer hold
 * their value for the whole run. r28 is here so that the allocator leaves it
 * alone, which is the mechanism rglob provides (see the comment in all.h);
 * nothing keeps a value in r28 across an instruction, so it is "reserved"
 * rather than "live".
 */
#define RGLOB (BIT(R28) | BIT(R29) | BIT(R30) | BIT(R31))

Target T_artisa = {
	.name = "artisa",
	.gpr0 = R0,
	.ngpr = NGPR,
	.fpr0 = F0,
	.nfpr = NFPR,
	.rglob = RGLOB,
	.nrglob = 4,
	.rsave = artisa_rsave,
	.nrsave = {NGPS, NFPS},
	.retregs = artisa_retregs,
	.argregs = artisa_argregs,
	.memargs = artisa_memargs,
	.abi0 = elimsb,
	.abi1 = artisa_abi,
	.isel = artisa_isel,
	.emitfn = artisa_emitfn,
	.emitdat = artisa_emitdat,
	.emitfin = artisa_emitfin,
	.asloc = ".L",
	.assym = "",
	.ascmt = {{";"}, {""}},
	.cansel = 0,
};

MAKESURE(rglob_in_range, (RGLOB & ~(BIT(R0+NGPR)-1)) == 0);
MAKESURE(rsave_size_ok, sizeof artisa_rsave == (NGPS+NFPS+1) * sizeof(int));
MAKESURE(csave_size_ok, sizeof artisa_csave == (NCSR+NFCS+1) * sizeof(int));
