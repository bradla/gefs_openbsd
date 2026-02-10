#include <sys/param.h>
#include <sys/systm.h>
#include <sys/atomic.h>
#include <sys/mount.h>
#include <sys/vnode.h>
#include <sys/malloc.h>

#include "u.h"
#include "avl.h"

#include "dat.h"
#include "fns.h"

Tree*
gefs_opensnap(char *label, int *flg)
{
	char *p, buf[Kvmax];
	Tree *t;
	vlong gen;
	Kvp kv;
	Key k;

	/* Klabel{"name"} => Ksnap{id} */
	if((p = packlbl(buf, sizeof(buf), label)) == nil)
		return nil;
	k.k = buf;
	k.nk = p - buf;
	if(btlookup(&fs->snap, &k, &kv, buf, sizeof(buf)) != 0)
		return nil;
	assert(kv.v.nv == 1+8+4);
	gen = UNPACK64(kv.v.v + 1);
	if(flg != nil)
		*flg = UNPACK32(kv.v.v + 1+8);

	t = malloc(sizeof(Tree), M_TEMP, M_NOWAIT | M_ZERO);
	if(t == nil)
		return nil;
	p = packsnap(buf, sizeof(buf), gen);
	k.k = buf;
	k.nk = p - buf;
	if(btlookup(&fs->snap, &k, &kv, buf, sizeof(buf)) != 0){
		free(t, M_TEMP, sizeof(Tree));
		return nil;
	}
	unpacktree(t, kv.v.v, kv.v.nv);
	t->memref = 1;
	t->memgen = fs->nextgen++;
	return t;
}

void
gefs_closesnap(Tree *t)
{
	if(t == nil)
		return;
	if(atomic_dec_int_nv(&t->memref) != 0)
		return;
	free(t, M_TEMP, sizeof(Tree));
}
