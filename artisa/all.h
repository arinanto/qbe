#include "../all.h"

/* ArtISA: 32 registers, r0..r31, all ordinary. The layout below is the
 * calling convention frozen in ../artcompiler/FEASIBILITY.md §5.2:
 *
 *   r0        return value, clobbered by any call   (caller-save)
 *   r1-r9     scratch                               (caller-save)
 *   r10-r15   arguments 1-6                         (caller-save)
 *   r16-r28   callee-save
 *   r29       data base, set once by crt0, read-only
 *   r30       stdout port, set once by crt0, read-only
 *   r31       stack pointer
 *
 * The allocatable range is r0..r28 and it is contiguous: the three
 * fixed-purpose registers sit above it, so everything inside [gpr0, gpr0+ngpr)
 * is allocatable and rsave alone decides caller against callee. That is why
 * ngpr is 29 and not 32 -- a register inside the range that must not be
 * allocated is what rglob is for, and "globally live" is not the same claim.
 */
enum ArtisaReg {
	R0 = RXX + 1, R1, R2, R3, R4, R5, R6, R7,
	R8, R9, R10, R11, R12, R13, R14, R15,
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27, R28, R29, R30, R31,

	NGPR = R28 - R0 + 1, /* allocatable: 29 */
	NGPS = R15 - R0 + 1, /* caller-save: 16 */
	NCSR = R28 - R16 + 1, /* callee-save: 13 */
};
MAKESURE(reg_not_tmp, R31 < (int)Tmp0);

/* targ.c */
extern int artisa_rsave[];
extern int artisa_csave[];

/* abi.c */
bits artisa_retregs(Ref, int[2]);
bits artisa_argregs(Ref, int[2]);
int artisa_memargs(int);
void artisa_abi(Fn *);

/* isel.c */
void artisa_isel(Fn *);

/* emit.c */
void artisa_emitfn(Fn *, FILE *);
void artisa_emitfin(FILE *);
