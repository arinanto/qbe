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
 * whichever ones the function actually uses (fn->reg).
 */
int artisa_csave[] = {
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27, R28,
	-1
};

/* Globally live: the data base, the stdout port and the stack pointer hold
 * their value for the whole run. They are above the allocatable range, so this
 * is descriptive -- QBE would not allocate them anyway.
 */
#define RGLOB (BIT(R29) | BIT(R30) | BIT(R31))

Target T_artisa = {
	.name = "artisa",
	.gpr0 = R0,
	.ngpr = NGPR,
	.fpr0 = 0,
	.nfpr = 0,
	.rglob = RGLOB,
	.nrglob = 3,
	.rsave = artisa_rsave,
	.nrsave = {NGPS, 0},
	.retregs = artisa_retregs,
	.argregs = artisa_argregs,
	.memargs = artisa_memargs,
	.abi0 = elimsb,
	.abi1 = artisa_abi,
	.isel = artisa_isel,
	.emitfn = artisa_emitfn,
	.emitfin = artisa_emitfin,
	.asloc = ".L",
	.assym = "",
	.cansel = 0,
};

MAKESURE(rsave_size_ok, sizeof artisa_rsave == (NGPS+1) * sizeof(int));
MAKESURE(csave_size_ok, sizeof artisa_csave == (NCSR+1) * sizeof(int));
