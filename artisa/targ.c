#include "all.h"

/* Caller-save, in the order QBE expects: the registers a call may clobber.
 * QBE treats every register in [gpr0, gpr0+ngpr) that is not listed here as
 * callee-save, so this list is the whole of the caller/callee split.
 */
int artisa_rsave[] = {
	R0, R1, R2, R3, R4, R5, R6, R7,
	R8, R9, R10, R11, R12, R13, R14, R15,
	-1
};

/* The complement, for the prologue/epilogue: emit.c walks this and saves
 * whichever ones the function actually uses (fn->reg). r28 is the emitter's
 * scratch and r29-r31 are fixed-purpose, so the list stops at r27.
 */
int artisa_csave[] = {
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27,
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
	.fpr0 = 0,
	.nfpr = 0,
	.rglob = RGLOB,
	.nrglob = 4,
	.rsave = artisa_rsave,
	.nrsave = {NGPS, 0},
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
MAKESURE(rsave_size_ok, sizeof artisa_rsave == (NGPS+1) * sizeof(int));
MAKESURE(csave_size_ok, sizeof artisa_csave == (NCSR+1) * sizeof(int));
