#include <sys/param.h>
#include <sys/malloc.h>
#include <sys/atomic.h>
#include <sys/types.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/mount.h>
#include <sys/vnode.h>

#include "u.h"
#include "avl.h"

#include "dat.h"
#include "fns.h"

void
gefs_lrudel(Blk *b)
{
	if(b == fs->chead)
		fs->chead = b->cnext;
	if(b == fs->ctail)
		fs->ctail = b->cprev;
	if(b->cnext != nil)
		b->cnext->cprev = b->cprev;
	if(b->cprev != nil)
		b->cprev->cnext = b->cnext;
	b->cnext = nil;
	b->cprev = nil;		
}

void
gefs_lrutop(Blk *b)
{
	rw_enter(&fs->lrulk, RW_WRITE);
	/*
	 * Someone got in first and did a
	 * cache lookup; we no longer want
	 * to put this into the LRU, because
	 * its now in use.
	 */
	assert(gefs_checkflag(b, 0, Bstatic));
	if(agetl(&b->ref) != 0){
		rw_exit(&fs->lrulk);
		return;
	}
	gefs_lrudel(b);
	if(fs->chead != nil)
		fs->chead->cprev = b;
	if(fs->ctail == nil)
		fs->ctail = b;
	b->cnext = fs->chead;
	fs->chead = b;
	wakeup(&fs->lrurz);
	rw_exit(&fs->lrulk);
}

void
gefs_lrubot(Blk *b)
{
	rw_enter(&fs->lrulk, RW_WRITE);
	/*
	 * Someone got in first and did a
	 * cache lookup; we no longer want
	 * to put this into the LRU, because
	 * its now in use.
	 */
	assert(gefs_checkflag(b, 0, Bstatic));
	if(agetl(&b->ref) != 0){
		rw_exit(&fs->lrulk);
		return;
	}
	gefs_lrudel(b);
	if(fs->ctail != nil)
		fs->ctail->cnext = b;
	if(fs->chead == nil)
		fs->chead = b;
	b->cprev = fs->ctail;
	fs->ctail = b;
	wakeup(&fs->lrurz);
	rw_exit(&fs->lrulk);
}

void
gefs_cacheins(Blk *b)
{
	Bucket *bkt;
	u32int h;

	h = gefs_ihash(b->bp.addr);
	bkt = &fs->bcache[h % fs->cmax];
	rw_enter(&fs->lrulk, RW_WRITE);
//	traceb("cache", b->bp);
	assert(gefs_checkflag(b, 0, Bstatic|Bcached));
	gefs_setflag(b, Bcached, 0);
	assert(b->hnext == nil);
	for(Blk *bb = bkt->b; bb != nil; bb = bb->hnext)
		assert(b != bb && b->bp.addr != bb->bp.addr);
	b->hnext = bkt->b;
	bkt->b = b;
	rw_exit(&fs->lrulk);
}

static void
gefs_cachedel_lk(vlong addr)
{
	Bucket *bkt;
	Blk *b, **p;
	u32int h;

	if(addr == -1)
		return;

	h = gefs_ihash(addr);
	bkt = &fs->bcache[h % fs->cmax];
	p = &bkt->b;
	for(b = bkt->b; b != nil; b = b->hnext){
		if(b->bp.addr == addr){
			/* FIXME: Until we clean up snap.c, we can have dirty blocks in cache */
			assert(gefs_checkflag(b, Bcached, Bstatic)); //Bdirty));
			*p = b->hnext;
			b->hnext = nil;
			gefs_setflag(b, 0, Bcached);
			break;
		}
		p = &b->hnext;
	}
}
void
gefs_cachedel(vlong addr)
{
	rw_enter(&fs->lrulk, RW_WRITE);
	gefs_cachedel_lk(addr);
	rw_exit(&fs->lrulk);
}

Blk*
gefs_cacheget(vlong addr)
{
	Bucket *bkt;
	u32int h;
	Blk *b;

	return NULL;

	h = gefs_ihash(addr);
	bkt = &fs->bcache[h % fs->cmax];
	rw_enter(&fs->lrulk, RW_WRITE);
	for(b = bkt->b; b != nil; b = b->hnext){
		if(b->bp.addr == addr){
			gefs_holdblk(b);
			gefs_lrudel(b);
			break;
		}
	}
	rw_exit(&fs->lrulk);

	return b;
}

/*
 * Pulls the block from the bottom of the LRU for reuse.
 */
Blk*
gefs_cachepluck(void)
{
	Blk *b;

	rw_enter(&fs->lrulk, RW_WRITE);
	while(fs->ctail == nil)
		rwsleep(&fs->lrurz, &fs->lrulk, PSWP, "cachepluck", 0);

	b = fs->ctail;
	assert(agetl(&b->ref) == 0);
	if(gefs_checkflag(b, Bcached, 0))
		gefs_cachedel_lk(b->bp.addr);
	assert(gefs_checkflag(b, 0, Bcached));
	gefs_lrudel(b);
	atomic_swap_uint(&b->flag, 0);
	b->lasthold = 0;
	b->lastdrop = 0;
	b->freed = 0;
	b->hnext = nil;
	rw_exit(&fs->lrulk);

	return gefs_holdblk(b);
}
