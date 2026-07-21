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

_Noreturn void
gefs_broke(char *fmt, ...)
{
	char buf[256];
	va_list ap;

	/* for now: a corrupt/failed block is fatal. later: go read-only. */
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	panic("gefs: %s", buf);
}
