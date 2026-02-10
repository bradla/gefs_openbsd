#include <sys/param.h>
#include <sys/systm.h>
#include <sys/atomic.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/kernel.h>
#include <sys/mount.h>
#include <sys/vnode.h>
#include <sys/lock.h>
#include <sys/malloc.h>

#include "u.h"
#include "avl.h"

#include "dat.h"
#include "fns.h"

Errctx **errctx;

label_t*
_waserror(void)
{
	Errctx *c;

	c = *errctx;
	c->nerrlab++;
	assert(c->nerrlab > 0 && c->nerrlab < Estacksz);
	return &c->errlab[c->nerrlab-1];
}

_Noreturn static void
errorv(char *fmt, va_list ap, int broke)
{
	Errctx *c;

	c = *errctx;
	vsnprintf(c->err, sizeof(c->err), fmt, ap);
	if(broke)
		printf("%s\n", c->err);
	assert(c->nerrlab > 0 && c->nerrlab < Estacksz);
	longjmp(&c->errlab[--c->nerrlab]);
}

_Noreturn void
broke(char *fmt, ...)
{
	va_list ap;

	atomic_add_int(&fs->rdonly, 1);
	va_start(ap, fmt);
	errorv(fmt, ap, 1);
}

_Noreturn void
error(char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	errorv(fmt, ap, 0);
}

_Noreturn void
nexterror(void)
{
	Errctx *c;

	c = *errctx;
	assert(c->nerrlab > 0 && c->nerrlab < Estacksz);
	longjmp(&c->errlab[--c->nerrlab]);
}


ushort
blkfill(Blk *b)
{
	/* stub - return 0 for now */
	return 0;
}

void
enqueue(Blk *b)
{
	/* stub - sync queue not implemented */
}

void
freeblk(Tree *t, Blk *b)
{
	/* stub - block freeing not implemented */
}

void
freebp(Tree *t, Bptr bp)
{
	/* stub - block freeing not implemented */
}
