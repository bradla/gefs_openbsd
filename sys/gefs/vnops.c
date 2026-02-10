#include <sys/param.h>
#include <sys/systm.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/kernel.h>
#include <sys/vnode.h>
#include <sys/lock.h>
#include <sys/rwlock.h>
#include <sys/mount.h>
#include <sys/malloc.h>

#include "u.h"
#include "avl.h"

#include "dat.h"
#include "fns.h"

static const char zeroblock[Blksz];

const struct vops gefs_vops;

static Fid*
dupfid(Fid *f)
{
	Fid *n;

	if((n = malloc(sizeof(Fid), M_TEMP, M_WAITOK | M_ZERO)) == nil)
		return nil;

	*n = *f;
	rw_init(&n->lk, IPL_NONE);
	aswapl(&n->ref, 2); /* one for dup, one for clunk */
	n->mode = -1;
	n->next = nil;
	if(n->mnt != nil)
		aincl(&n->mnt->ref, 1);
	aincl(&n->dent->ref, 1);
	aincl(&n->dir->ref, 1);
	return n;
}

static void
putfid(Fid *f)
{
	if(aincl(&f->ref, -1) != 0)
		return;
	clunkdent(f->mnt, f->dent);
	clunkdent(f->mnt, f->dir);
	clunkmount(f->mnt);
	free(f, M_TEMP, sizeof(Fid));
}

static void
dkey(Key *k, vlong up, char *name, char *buf, int nbuf)
{
	char *p;

	p = packdkey(buf, nbuf, up, name);
	k->k = buf;
	k->nk = p - buf;
}

int
gefs_findparent(Tree *t, vlong up, vlong *qpath, char **name, char *buf, int nbuf)
{
	char *p, kbuf[Keymax];
	Kvp kv;
	Key k;

	p = packsuper(kbuf, sizeof(kbuf), up);
	k.k = kbuf;
	k.nk = p - kbuf;
	if(!btlookup(t, &k, &kv, buf, nbuf))
		error(Esrch);
	*name = unpackdkey(kv.v.v, kv.v.nv, qpath);
	return 1;
}

int
gefs_lookup(void *v)
{
	struct vop_lookup_args *ap = v;
	struct componentname *cnp = ap->a_cnp;
	char kbuf[Maxent], kvbuf[Kvmax], *name;
	int duid, dgid, dmode;
	vlong up, upup, prev;
	Dent *dent, *dir;
	Fid *o, *f;
	Mount *mnt;
	Amsg *ao;
	Tree *t;
	Xdir d;
	Kvp kv;
	Key k;
	int e;

	printf("gefs_lookup\n");
	o = ap->a_dvp->v_data;
	rw_enter(&o->lk, RW_READ);
	t = agetp(&o->mnt->root);
	mnt = o->mnt;
	up = o->pqpath;
	prev = o->qpath;
	rw_enter(&o->dent->lk, RW_READ);
	d = o->dent->d;
	rw_exit(&o->dent->lk);
	duid = d.uid;
	dgid = d.gid;
	dmode = d.mode;
	name = cnp->cn_nameptr;
	if(strlen(name) > Maxname)
		error(Elength);
//	if(fsaccess(o, d.mode, d.uid, d.gid, DMEXEC) != 0)
//		break;
	if(cnp->cn_flags & ISDOTDOT){
//		if(up == -1 && o->fromdump){
//			mnt = fs->snapmnt;
//			filldumpdir(&d);
//			prev = -1ULL;
//			up = -1ULL;
//			r.wqid[i] = d.qid;
//			continue;
//		}
		gefs_findparent(t, up, &prev, &name, kbuf, sizeof(kbuf));
	}else if(d.qid.path == Qdump){
		mnt = getmount(name);	/* mnt leaked on error() */
		name = "";
		prev = -1ULL;
		t = agetp(&mnt->root);
	}else if(strcmp(name, ".") == 0){
		vref(ap->a_dvp);
		*ap->a_vpp = ap->a_dvp;
		goto Out;
	}else{
		up = prev;
		duid = d.uid;
		dgid = d.gid;
		dmode = d.mode;
		dkey(&k, prev, name, kbuf, sizeof(kbuf));
		if(!btlookup(t, &k, &kv, kvbuf, sizeof(kvbuf))){
			e = ENOENT;
			goto Out;
		}
		kv2dir(&kv, &d);
		prev = d.qid.path;
	}
	ao = nil;
	if((dent = getdent(mnt, up, &d)) == NULL)
		goto Out;
	if((f = dupfid(o)) == nil)
		error(Efid);
	if(up == -1ULL){
		/* the root contains itself, I guess */
		dir = getdent(mnt, up, &d);
	}else{
		gefs_findparent(t, up, &upup, &name, kbuf, sizeof(kbuf));
		dkey(&k, upup, name, kbuf, sizeof(kbuf));
		if(!btlookup(t, &k, &kv, kvbuf, sizeof(kvbuf)))
			broke("missing parent");
		kv2dir(&kv, &d);
		dir = getdent(mnt, upup, &d);
	}
	clunkdent(f->mnt, f->dent);
	clunkdent(f->mnt, f->dir);
	if(mnt != f->mnt){
		clunkmount(f->mnt);
		aincl(&mnt->ref, 1);
		f->mnt = mnt;
	}
	f->qpath = d.qid.path;
	f->pqpath = up;
	f->dent = dent;
	f->dir = dir;
	f->duid = duid;
	f->dgid = dgid;
	f->dmode = dmode;
	rw_exit(&f->lk);
	putfid(f);


Out3:
	clunkdent(mnt, dent);
Out:
	rw_exit(&o->lk);
	*ap->a_vpp = NULL;
	return e;
}

int
gefs_open(void *v)
{
#ifdef NOTYET
	struct vop_open_args *ap = v;
	struct vnode *vp = ap->a_vp;
	char *p, *e, buf[Kvmax];
	int mbits;
	Tree *t;
	Fcall r;
	Xdir d;
	Fid *f;
	Kvp kv;
	Msg mb;

	mbits = mode2bits(m->mode);
	if((f = getfid(m->conn, m->fid)) == nil)
		error(Enofid);
	if(waserror()){
		putfid(f);
		nexterror();
	}
	if(m->mode & OTRUNC)
		truncwait(f->dent, id);
	t = agetp(&f->mnt->root);
	if((f->qpath & Qdump) != 0){
		filldumpdir(&d);
	}else{
		if(!btlookup(t, f->dent, &kv, buf, sizeof(buf)))
			error(Esrch);
		kv2dir(&kv, &d);
	}
	wlock(f->dent);
	if(waserror()){
		wunlock(f->dent);
		nexterror();
	}
	if(f->dent->gone)
		error(Ephase);
	if((f->dent->qid.type & QTEXCL) && agetl(&f->dent->ref) != 1)
		error(Elocked);
	if(m->mode & ORCLOSE)
		if((e = candelete(f)) != nil)
			error(e);
	if(fsaccess(f, d.mode, d.uid, d.gid, mbits) == -1)
		error(Eperm);
	f->dent->length = d.length;
	wunlock(f->dent);
	poperror();

	wlock(f);
	if(waserror()){
		wunlock(f);
		nexterror();
	}
	if(f->mode != -1)
		error(Einuse);
	if(m->mode & ORCLOSE){
		f->rclose = emalloc(sizeof(Amsg), 1);
		if(waserror()){
			free(f->rclose);
			f->rclose = nil;
			nexterror();
		}
	}
	if((m->mode & OTRUNC) && !(f->dent->mode & DMAPPEND)){
		wlock(f->dent);
		if(waserror()){
			wunlock(f->dent);
			freeamsg(*ao);
			*ao = nil;
			nexterror();
		}
		*ao = emalloc(sizeof(Amsg), 1);
		qlock(&f->dent->trunclk);
		f->dent->trunc = 1;
		qunlock(&f->dent->trunclk);
		aincl(&f->dent->ref, 1);
		aincl(&f->mnt->ref, 1);
		(*ao)->op = AOclear;
		(*ao)->mnt = f->mnt;
		(*ao)->qpath = f->qpath;
		(*ao)->off = 0;
		(*ao)->end = f->dent->length;
		(*ao)->dent = f->dent;

		f->dent->muid = f->uid;
		f->dent->qid.vers++;
		f->dent->length = 0;

		mb.op = Owstat;
		p = buf;
		p[0] = Owsize|Owmuid;	p += 1;
		PACK64(p, 0);		p += 8;
		PACK32(p, f->uid);	p += 4;
		mb.k = f->dent->k;
		mb.nk = f->dent->nk;
		mb.v = buf;
		mb.nv = p - buf;

		upsert(f->mnt, &mb, 1);
		wunlock(f->dent);
		poperror();
	}
	f->mode = mode2bits(m->mode);
	if(m->mode & ORCLOSE)
		poperror();	/* free(f->rclose) */

	r.type = Ropen;
	r.qid = d.qid;
	r.iounit = f->iounit;

	wunlock(f);
	poperror();
	putfid(f);
	poperror();
	return 0;
#endif
	return 0;
}

int
gefs_close(void *v)
{
	printf("gefs_close: unimplemented\n");
	return EOPNOTSUPP;
}

int
gefs_access(void *v)
{
#ifdef NOTYET
	struct vop_access_args *ap = v;
	struct vnode *vp = ap->a_vp;
	mode_t mode = ap->a_mode;
	Fid *f = vp->v_data;

	/*
	 * Disallow write attempts on read-only file systems;
	 * unless the file is a socket, fifo, or a block or
	 * character device resident on the file system.
	 */
	if (mode & VWRITE) {
		switch (vp->v_type) {
			int error;
		case VDIR:
		case VLNK:
		case VREG:
			if (vp->v_mount->mnt_flag & MNT_RDONLY)
				return (EROFS);

			if ((error = getinoquota(ip)) != 0)
				return (error);
			break;
		case VBAD:
		case VBLK:
		case VCHR:
		case VSOCK:
		case VFIFO:
		case VNON:
			break;

		}
	}
	return (vaccess(vp->v_type, DIP(ip, mode), DIP(ip, uid), DIP(ip, gid),
	    mode, ap->a_cred));
#endif
	return 0;
}

int
gefs_getattr(void *v)
{
	struct vop_getattr_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct vattr *vap = ap->a_vap;
	Fid *f = vp->v_data;

	printf("gefs getattr\n");
	rw_enter(&f->dent->lk, RW_WRITE);
	vattr_null(vap);
	dir2statbuf(&f->dent->d, vap);
	rw_exit(&f->dent->lk);
	return 0;
}

Blk*
gefs_readb(Tree *t, Fid *f, vlong o, vlong *fop)
{
	char buf[Offksz], kvbuf[Offksz+32];
	vlong fb;
	Bptr bp;
	Key k;
	Kvp kv;

	fb = o & ~(Blksz-1);
	*fop = o & (Blksz-1);

	k.k = buf;
	k.nk = sizeof(buf);
	k.k[0] = Kdat;
	PACK64(k.k+1, f->qpath);
	PACK64(k.k+9, fb);

	if(!btlookup(t, &k, &kv, kvbuf, sizeof(kvbuf)))
		return nil;

	bp = unpackbp(kv.v.v, kv.v.nv);
	return getblk(bp, GBraw);
}


int
gefs_read(void *v)
{
	struct vop_read_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	Fid *f = vp->v_data;
	vlong n, c, o, fo;
	Dent *e;
	Tree *t;
	Blk *b;
	int error = 0;

	rw_enter(&f->lk, RW_READ);
	e = f->dent;
	rw_enter(&e->lk, RW_READ);
	if(uio->uio_offset >= e->d.length){
		rw_exit(&e->lk);
		rw_exit(&f->lk);
		return 0;
	}
	t = f->mnt->root;
	c = uio->uio_resid;
	o = uio->uio_offset;
	if(o + c > e->d.length)
		c = e->d.length - o;
	while(c > 0){
		b = gefs_readb(t, f, o, &fo);
		n = Blksz - fo;
		if(n > c)
			n = c;
		if(b == nil)
			error = uiomove((char *)zeroblock + fo, n, uio);
		else{
			error = uiomove(b->data + fo, n, uio);
			dropblk(b);
		}
		if(error)
			break;
		o += n;
		c -= n;
	}
	rw_exit(&e->lk);
	rw_exit(&f->lk);
	return error;
}

int
gefs_readdir(void *v)
{
	struct vop_readdir_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	Fid *f = vp->v_data;
	char pfx[Dpfxsz];
	char buf[512];
	int ns, e = 0;
	Tree *t;
	Scan *s;

	rw_enter(&f->lk, RW_WRITE);
	s = f->scan;
	t = f->mnt->root;
	if(s != nil && s->offset != 0 && s->offset != uio->uio_offset){
		rw_exit(&f->lk);
		return EINVAL;
	}
	if(s == nil || uio->uio_offset == 0){
		s = malloc(sizeof(Scan), M_TEMP, M_WAITOK | M_ZERO);
		packdkey(pfx, sizeof(pfx), f->qpath, nil);
		btnewscan(s, pfx, sizeof(pfx));
		if(f->scan != nil)
			free(f->scan, M_TEMP, sizeof(Scan));
		f->scan = s;
	}
	if(s->donescan){
		goto Out;
	}
	if(s->overflow){
		ns = kv2dirent(&s->kv, buf, sizeof(buf));
		if(ns <= 0 || ns > uio->uio_resid)
			goto Out;
		e = uiomove(buf, ns, uio);
		if(e)
			goto Out;
		s->overflow = 0;
	}
	if((e = btenter(t, s)) != 0){
		goto Out;
	}
	while(uio->uio_resid > 0){
		ns = btnext(s, &s->kv);
		if(ns < 0){
			e = ENOMEM;
			break;
		}
		if(ns == 0){
			break;
}
		ns = kv2dirent(&s->kv, buf, sizeof(buf));
		if(ns <= 0 || ns > uio->uio_resid){
			s->overflow = 1;
			break;
		}
		e = uiomove(buf, ns, uio);
		if(e)
			break;
	}
	btexit(s);
	s->offset = uio->uio_offset;
Out:
	rw_exit(&f->lk);
	return e;
}

int
gefs_inactive(void *v)
{
	struct vop_inactive_args *ap = v;
	printf("gefs_inactive\n");
	VOP_UNLOCK(ap->a_vp);
	return 0;
}

int
gefs_reclaim(void *v)
{
	struct vop_reclaim_args *ap = v;
	struct vnode *vp = ap->a_vp;
	Fid *f = vp->v_data;

	if(f != nil){
		clunkdent(f->mnt, f->dent);
		if(f->dir != f->dent)
			clunkdent(f->mnt, f->dir);
		free(f, M_TEMP, sizeof(Fid));
	}
	vp->v_data = NULL;
	return 0;
}


const struct vops gefs_vops = {
	.vop_lookup	= gefs_lookup,
	.vop_create	= (void *)eopnotsupp,
	.vop_mknod	= (void *)eopnotsupp,
	.vop_open	= gefs_open,
	.vop_close	= gefs_close,
	.vop_access	= gefs_access,
	.vop_getattr	= gefs_getattr,
	.vop_setattr	= (void *)eopnotsupp,
	.vop_read	= gefs_read,
	.vop_write	= (void *)eopnotsupp,
	.vop_ioctl	= (void *)eopnotsupp,
	.vop_kqfilter	= (void *)eopnotsupp,
	.vop_revoke	= vop_generic_revoke,
	.vop_fsync	= nullop,
	.vop_remove	= (void *)eopnotsupp,
	.vop_link	= (void *)eopnotsupp,
	.vop_rename	= (void *)eopnotsupp,
	.vop_mkdir	= (void *)eopnotsupp,
	.vop_rmdir	= (void *)eopnotsupp,
	.vop_symlink	= (void *)eopnotsupp,
	.vop_readdir	= gefs_readdir,
	.vop_readlink	= (void *)eopnotsupp,
	.vop_abortop	= vop_generic_abortop,
	.vop_inactive	= gefs_inactive,
	.vop_reclaim	= gefs_reclaim,
	.vop_lock	= nullop,
	.vop_unlock	= nullop,
	.vop_bmap	= vop_generic_bmap,
	.vop_strategy	= (void *)eopnotsupp,
	.vop_print	= NULL,
	.vop_islocked	= nullop,
	.vop_pathconf	= (void *)eopnotsupp,
	.vop_advlock	= (void *)eopnotsupp,
	.vop_bwrite	= (void *)eopnotsupp,
};
