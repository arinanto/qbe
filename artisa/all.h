#include "../all.h"

/* ArtISA: two banks of 32 registers, r0..r31 (integers) and f0..f31 (f64).
 * The layout below extends the calling convention frozen in
 * ../artcompiler/FEASIBILITY.md §5.2 to the float bank:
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
 *   f0        float return value                     (caller-save)
 *   f1-f9     scratch                               (caller-save)
 *   f10-f15   float arguments 1-6                   (caller-save)
 *   f16-f30   callee-save
 *   f31       the emitter's float scratch, never allocated
 *
 * ngpr spans the whole integer file, r0..r31. That is not an accident and it
 * is not "32 allocatable registers": register allocation walks every register
 * of the function's live-in set and asserts it found a register (rega.c's
 * radd), and the live-in set of a block is where rglob lives -- so a register
 * named in rglob but outside [gpr0, gpr0+ngpr) trips that assert. What keeps a
 * register *out* of the allocator is rglob itself: ralloctry() will not hand
 * out a register that is already in the block's live mask, and spill() treats
 * every rglob register as live. rv64 and arm64 end ngpr at their highest
 * numbered register for the same reason (NGPR = RA - T0 + 1, SP - R0 + 1).
 *
 * QBE reserves value Tmp0 = NBit = 64 as the first temporary, and register
 * values start at 1 (0 is "no reference"), so at most 63 registers fit.
 * The 32 integer registers take 1..32; the float bank therefore exposes only
 * f0..f30 (values 33..63). f31 keeps its hardware number and serves as the
 * emitter's float scratch, outside the enum and never allocated.
 */
enum ArtisaReg {
	R0 = RXX + 1, R1, R2, R3, R4, R5, R6, R7,
	R8, R9, R10, R11, R12, R13, R14, R15,
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27, R28, R29, R30, R31,

	F0, F1, F2, F3, F4, F5, F6, F7,
	F8, F9, F10, F11, F12, F13, F14, F15,
	F16, F17, F18, F19, F20, F21, F22, F23,
	F24, F25, F26, F27, F28, F29, F30,

	NGPR = R31 - R0 + 1, /* the allocator's integer range: 32 */
	NGPS = R15 - R0 + 1, /* caller-save GPRs: 16 */
	NCSR = R27 - R16 + 1, /* callee-save GPRs: 12 */
	NFPR = F30 - F0 + 1, /* the allocator's float range: 31 */
	NFPS = F15 - F0 + 1, /* caller-save FPRs: 16 */
	NFCS = F30 - F16 + 1, /* callee-save FPRs: 15 */
};

#define RSCR R28 /* emitter scratch, never allocated */
MAKESURE(reg_not_tmp, R31 < (int)Tmp0);
MAKESURE(freg_not_tmp, F30 < (int)Tmp0);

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
