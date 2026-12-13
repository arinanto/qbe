#include "../all.h"

/* ArtISA: 32 registers, r0..r31, all ordinary. The layout below is the
 * calling convention frozen in ../artcompiler/FEASIBILITY.md §5.2:
 *
 *   r0        return value, clobbered by any call   (caller-save)
 *   r1-r9     scratch                               (caller-save)
 *   r10-r15   arguments 1-6                         (caller-save)
 *   r16-r27   callee-save
 *   r28       the emitter's scratch (see RSCR below), never allocated
 *   r29       data base, set once by crt0, read-only
 *   r30       stdout port, set once by crt0, read-only
 *   r31       stack pointer
 *
 * ngpr spans the whole register file, r0..r31. That is not an accident and it
 * is not "32 allocatable registers": register allocation walks every register
 * of the function's live-in set and asserts it found a register (rega.c's
 * radd), and the live-in set of a block is where rglob lives -- so a register
 * named in rglob but outside [gpr0, gpr0+ngpr) trips that assert. What keeps a
 * register *out* of the allocator is rglob itself: ralloctry() will not hand
 * out a register that is already in the block's live mask, and spill() treats
 * every rglob register as live. rv64 and arm64 end ngpr at their highest
 * numbered register for the same reason (NGPR = RA - T0 + 1, SP - R0 + 1).
 */
enum ArtisaReg {
	R0 = RXX + 1, R1, R2, R3, R4, R5, R6, R7,
	R8, R9, R10, R11, R12, R13, R14, R15,
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27, R28, R29, R30, R31,

	NGPR = R31 - R0 + 1, /* the allocator's whole range: 32 */
	NGPS = R15 - R0 + 1, /* caller-save: 16 */
	NCSR = R27 - R16 + 1, /* callee-save: 12 */
};

#define RSCR R28 /* emitter scratch, never allocated */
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
void artisa_emitdat(Dat *, FILE *);
void artisa_emitfin(FILE *);
