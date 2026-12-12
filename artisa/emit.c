#include "all.h"

/* QBE calls emitfin unconditionally at the end of a translation unit. ArtISA
 * images are not ELF: they are customasm text assembled by `artvm asm`, which
 * places labels and packs the container itself, so there is no section or
 * symbol table to close here. It exists so the target can be registered.
 */
void
artisa_emitfin(FILE *f)
{
	(void)f;
}

void
artisa_emitfn(Fn *fn, FILE *f)
{
	(void)f;
	die("artisa: function emission not implemented yet (%s)", fn->name);
}
