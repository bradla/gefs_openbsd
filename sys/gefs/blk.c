#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/kernel.h>
#include <sys/vnode.h>
#include <sys/lock.h>
#include <sys/mount.h>
#include <sys/buf.h>
#include <sys/fcntl.h>
#include <sys/disklabel.h>
#include <sys/ioctl.h>
#include <sys/malloc.h>
#include <sys/dirent.h>
#include <sys/disk.h>
#include <sys/dkio.h>
#include <sys/stdint.h>

#include "u.h"
#include "avl.h"

#include "dat.h"
#include "fns.h"

int
gefs_readblk(Blk *b, Bptr bp, int flg)
{
	struct buf *buf;
	vlong xh, ck;
	char *p;
	int e;

	if((e = bread(fs->dev, bp.addr/DEV_BSIZE, Blksz, &buf)) != 0)
		return e;

	/* get our own buffer and copy data, then release bread's buffer */
	b->b = geteblk(Blksz);
	if(b->b == nil){
		brelse(buf);
		return ENOMEM;
	}
	memcpy(b->b->b_data, buf->b_data, Blksz);
	brelse(buf);

	b->cnext = nil;
	b->cprev = nil;
	b->hnext = nil;

	b->bp.addr = bp.addr;
	b->bp.hash = -1;
	b->bp.gen = -1;

	b->nval = 0;
	b->valsz = 0;
	b->nbuf = 0;
	b->bufsz = 0;
	b->logsz = 0;

	p = b->b->b_data + 2;
	b->type = (flg&GBraw) ? Tdat : UNPACK16(b->b->b_data+0);
	switch(b->type){
	default:
		broke("invalid block type %d @%llx", b->type, bp);
		break;
	case Tdat:
	case Tsuper:
		b->data = b->b->b_data;
		break;
	case Tarena:
		b->data = p;
		break;
	case Tdlist:
	case Tlog:
		b->logsz = UNPACK16(p);		p += 2;
		b->logh = UNPACK64(p);		p += 8;
		b->logp = unpackbp(p, Ptrsz);	p += Ptrsz;
		b->data = p;
		break;
	case Tpivot:
		b->nval = UNPACK16(p);		p += 2;
		b->valsz = UNPACK16(p);		p += 2;
		b->nbuf = UNPACK16(p);		p += 2;
		b->bufsz = UNPACK16(p);		p += 2;
		b->data = p;
		break;
	case Tleaf:
		b->nval = UNPACK16(p);		p += 2;
		b->valsz = UNPACK16(p);		p += 2;
		b->data = p;
		break;
	}
	if(b->type == Tlog || b->type == Tdlist){
		xh = b->logh;
		ck = gefs_bufhash(b->data, b->logsz);
	}else{
		xh = bp.hash;
		ck = gefs_blkhash(b);
	}
	if((flg&GBnochk) == 0 && ck != xh)
		broke("%s: %ullx %llux != %llux", Ecorrupt, bp.addr, xh, ck);
	return 0;
}

int
gefs_checkflag(Blk *b, int set, int clr)
{
	long v;

	v = agetl(&b->flag);
	return (v & (set|clr)) == set;
}

void
gefs_setflag(Blk *b, int set, int clr)
{
	long ov, nv;

	while(1){
		ov = agetl(&b->flag);
		nv = (ov & ~clr) | set;
		if(atomic_cas_uint(&b->flag, ov, nv))
			break;
	}
}


Blk*
gefs_newdblk(Tree *t, vlong hint, int seq)
{
#ifdef NOTYET
	vlong bp;
	Blk *b;

	bp = gefs_blkalloc(Tdat, hint, seq);
	b = gefs_cachepluck();
	gefs_initblk(b, bp, t->memgen, Tdat);
	return b;
#endif
	return NULL;
}

Blk*
gefs_newblk(Tree *t, int ty)
{
#ifdef NOTYET
	vlong bp;
	Blk *b;

	bp = blkalloc(ty, 0, 0);
	b = cachepluck();
	initblk(b, bp, t->memgen, ty);
	return b;
#endif
	return NULL;
}

Blk*
gefs_dupblk(Tree *t, Blk *b)
{
#ifdef NOTYET
	Blk *r;

	if((r = newblk(t, b->type)) == nil)
		return nil;

	tracex("dup" , b->bp, b->type, t->gen);
	r->bp.hash = -1;
	r->nval = b->nval;
	r->valsz = b->valsz;
	r->nbuf = b->nbuf;
	r->bufsz = b->bufsz;
	r->logsz = b->logsz;
	memcpy(r->buf, b->buf, sizeof(r->buf));
	return r;
#endif
	return NULL;
}

Blk*
gefs_getblk(Bptr bp, int flg)
{
	Blk *b;
	int i;

	i = gefs_ihash(bp.addr) % nelem(fs->blklk);
//	mtx_enter(&fs->blklk[i]);
	b = emalloc(sizeof(Blk), 1);
	if(gefs_readblk(b, bp, flg) != 0){
		free(b, M_TEMP, sizeof(Blk));
		return nil;
	}
	b->bp.gen = bp.gen;
//	gefs_cacheins(b);
//	mtx_leave(&fs->blklk[i]);
	return b;
}

Blk*
gefs_holdblk(Blk *b)
{
	aincl(&b->ref, 1);
	return b;
}

void
gefs_dropblk(Blk *b)
{
	if(b == nil || aincl(&b->ref, -1) != 0)
		return;
	if(b->b != nil)
		brelse(b->b);
	free(b, M_TEMP, sizeof(Blk));
}

