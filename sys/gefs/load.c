#include <sys/param.h>
#include <sys/systm.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/kernel.h>
#include <sys/vnode.h>
#include <sys/lock.h>
#include <sys/specdev.h> /* XXX */	/* defines v_rdev */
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

Gefs	*fs;

int
gefs_rangecmp(Avl *a, Avl *b)
{
	if(((Arange*)a)->off < ((Arange*)b)->off)
		return -1;
	if(((Arange*)a)->off > ((Arange*)b)->off)
		return 1;
	return 0;
}

int
gefs_loadarena(Arena *a, Bptr hd)
{
	Blk *h0, *h1, *b;
	Bptr bp;

	/* try to load block pointers with consistency check */
	bp = hd;
	h0 = gefs_getblk(bp, 0);
	bp.addr += Blksz;
	h1 = gefs_getblk(bp, 0);

	/* if neither head nor tail is consistent, we're hosed */
	b = (h0 != nil) ? h0 : h1;
	if(b == nil)
		return -1;

	/* otherwise, we could have crashed mid-pass, just load the blocks */
	bp = hd;
	if(h0 == nil)
		h0 = gefs_getblk(bp, GBnochk);
	bp.addr += Blksz;
	if(h1 == nil)
		h1 = gefs_getblk(bp, GBnochk);

	unpackarena(a, b->data, Arenasz);
	if((a->free = avlcreate(gefs_rangecmp)) == nil)
		return -1;

	/* allocate in-memory log working buffers */
	if((a->logbuf[0] = malloc(sizeof(Blk), M_TEMP, M_WAITOK|M_ZERO)) == NULL)
		return -1;
	if((a->logbuf[1] = malloc(sizeof(Blk), M_TEMP, M_WAITOK|M_ZERO)) == NULL)
		return -1;
	a->logbuf[0]->b = geteblk(Blksz);
	a->logbuf[1]->b = geteblk(Blksz);
	if(a->logbuf[0]->b == nil || a->logbuf[1]->b == nil)
		return -1;
	a->logbuf[0]->data = a->logbuf[0]->b->b_data;
	a->logbuf[1]->data = a->logbuf[1]->b->b_data;
	a->logbuf[0]->bp = (Bptr){-1, -1, -1};
	a->logbuf[1]->bp = (Bptr){-1, -1, -1};
	gefs_setflag(a->logbuf[0], Bstatic, 0);
	gefs_setflag(a->logbuf[1], Bstatic, 0);
	a->h0 = h0;
	a->h1 = h1;
	a->used = a->size;
	return 0;
}

Dent*
getdent(Mount *mnt, vlong pqid, Xdir *d)
{
	Dent *de;
	char *e;
	u32int h;

	h = gefs_ihash(d->qid.path) % Ndtab;
	rw_enter(&mnt->dtablk, RW_WRITE);
	for(de = mnt->dtab[h]; de != nil; de = de->next){
		if(de->d.qid.path == d->qid.path){
			atomic_inc_int(&de->ref);
			goto Out;
		}
	}
	de = malloc(sizeof(Dent), M_TEMP, M_NOWAIT | M_ZERO);
	if(de == nil){
		rw_exit(&mnt->dtablk);
		return nil;
	}
	de->d = *d;
	de->ref = 1;
	de->up = pqid;
	e = packdkey(de->buf, sizeof(de->buf), pqid, d->name);
	de->k.k = de->buf;
	de->k.nk = e - de->buf;
	de->d.name = de->buf + 11;
	de->next = mnt->dtab[h];
	mnt->dtab[h] = de;
Out:
	rw_exit(&mnt->dtablk);
	return de;
}

void
clunkdent(Mount *mnt, Dent *de)
{
	Dent *e, **pe;
	u32int h;

	if(de == nil)
		return;
	h = gefs_ihash(de->d.qid.path) % Ndtab;
	rw_enter(&mnt->dtablk, RW_WRITE);
	if(atomic_dec_int_nv(&de->ref) != 0){
		rw_exit(&mnt->dtablk);
		return;
	}
	pe = &mnt->dtab[h];
	for(e = mnt->dtab[h]; e != nil; e = e->next){
		if(e == de){
			*pe = e->next;
			break;
		}
		pe = &e->next;
	}
	rw_exit(&mnt->dtablk);
	free(de, M_TEMP, sizeof(Dent));
}

Mount*
gefs_getmount(char *name)
{
	Mount *mnt, *hd;
	Tree *t;
	int flg;

	if(strcmp(name, "dump") == 0){
		aincl(&fs->snapmnt->ref, 1);
		return fs->snapmnt;
	}

	rw_enter(&fs->mountlk, RW_WRITE);
	hd = agetp(&fs->mounts);
	for(mnt = hd; mnt != nil; mnt = mnt->next){
		if(strcmp(name, mnt->name) == 0){
			aincl(&mnt->ref, 1);
			rw_exit(&fs->mountlk);
			return mnt;
		}
	}
	if((mnt = malloc(sizeof(*mnt), M_TEMP, M_WAITOK|M_ZERO)) == NULL){
		rw_exit(&fs->mountlk);
		return NULL;
	}
	aswapl(&mnt->ref, 1);
	snprintf(mnt->name, sizeof(mnt->name), "%s", name);
	if((t = gefs_opensnap(name, &flg)) == nil){
		rw_exit(&fs->mountlk);
		free(mnt, M_TEMP, sizeof(*mnt));
		return NULL;
	}
	mnt->flag = flg;
	aswapp(&mnt->root, t);
	mnt->next = hd;
//	loadautos(mnt);

	aswapp(&fs->mounts, mnt);
	rw_exit(&fs->mountlk);
	return mnt;
}

int
gefs_attach(struct mount *mp, char *aname, struct vnode **vpp)
{
	char dbuf[Kvmax], kvbuf[Kvmax];
	struct vnode *vp;
	Mount *mnt;
	Dent *de;
	Tree *t;
	Fid *f;
	char *p;
	int e;
	Xdir d;
	Kvp kv;
	Key dk;

	if((e = getnewvnode(VT_GEFS, mp, &gefs_vops, &vp)) != 0){
		return e;
}

	if((mnt = gefs_getmount(aname)) == nil)
		error(Enosnap);
//	if(strcmp(aname, "dump") == 0){
//		if(uid == noneid)
//			error(Eperm);
//		memset(&d, 0, sizeof(d));
//		filldumpdir(&d);
//	}else{
	{
		if((t = gefs_opensnap(aname, nil)) == nil){
			vput(vp);
			return ENOENT;
		}
		p = packdkey(dbuf, sizeof(dbuf), -1ULL, "");
		dk.k = dbuf;
		dk.nk = p - dbuf;
		if((e = btlookup(t, &dk, &kv, kvbuf, sizeof(kvbuf))) != 0){
			gefs_closesnap(t);
			vput(vp);
			return e;
		}
		kv2dir(&kv, &d);
		gefs_closesnap(t);
	}

	de = getdent(mnt, -1, &d);
	if(de == nil){
		vput(vp);
		return ENOMEM;
	}

	f = malloc(sizeof(*f), M_TEMP, M_WAITOK | M_ZERO);
	f->fid = ~0U;
	f->mnt = mnt;
	f->qpath = d.qid.path;
	f->pqpath = d.qid.path;
	f->mode = -1;
	f->iounit = Blksz;
	f->dent = de;
	f->dir = de;
	f->uid = 0;
	f->duid = d.uid;
	f->dgid = d.gid;
	f->dmode = d.mode;
	rw_init(&f->lk, "gefs");

	vp->v_type = VDIR;
	vp->v_flag |= VROOT;
	vp->v_data = f;
	vn_lock(vp, LK_EXCLUSIVE | LK_RETRY);
	*vpp = vp;
	return 0;
}

int
gefs_root(struct mount *mp, struct vnode **vpp)
{
	return gefs_attach(mp, "main", vpp);
}

int
gefs_mount(struct mount *mp, const char *path, void *data,
    struct nameidata *ndp, struct proc *p)
{
	struct gefs_args *args = data;
	struct vnode *devvp;
	char fspec[MNAMELEN];
	char fname[MNAMELEN];
	struct disklabel dl;
	Bptr bhd, btl;
	int ok1, ok2;
	Mount *dump;
	Arena *a;
	int i, e;
	vlong eb;

	dump = NULL;
	printf("mounting %s\n", path);
	if (mp->mnt_flag & MNT_UPDATE) {
		printf("no updates allowed\n");
		return ENODEV;
	}
	if(fs != nil){
		printf("FIXME: only one gefs at a time");
		return ENODEV;
	}

	if((e = copyinstr(args->fspec, fspec, sizeof(fspec), NULL)) != 0)
		goto error;
	printf("gefs_mount: fspec=%s, path=%s\n", fspec, path);
	if (disk_map(fspec, fname, sizeof(fname), DM_OPENBLCK) == -1)
		bcopy(fspec, fname, sizeof(fname));
	NDINIT(ndp, LOOKUP, FOLLOW, UIO_SYSSPACE, fname, p);
	if ((e = namei(ndp)) != 0){
		goto error;
	}
	devvp = ndp->ni_vp;
	if (devvp->v_type != VBLK) {
		e = ENOTBLK;
		goto error;
	}
	if (major(devvp->v_rdev) >= nblkdev) {
		e = ENXIO;
		goto error;
	}
	if((e = VOP_OPEN(devvp, FREAD|FWRITE, FSCRED, p)) != 0)
		goto error;
  	if((e = VOP_IOCTL(devvp, DIOCGDINFO, (caddr_t)&dl, FREAD, NOCRED, curproc)) != 0){
		goto error1;
	}
	eb =DL_GETDSIZE(&dl)*dl.d_secsize;
	eb = eb - (eb%Blksz) - Blksz;
	bhd = (Bptr){0, -1, -1};
	btl = (Bptr){eb, -1, -1};

	if((fs = emalloc(sizeof(Gefs), 1)) == nil)
		return ENOMEM;
	if((dump = malloc(sizeof(Mount), M_TEMP, M_WAITOK|M_ZERO)) == NULL)
		return ENOMEM;

	fs->dev = devvp;

	rw_init(&fs->lrulk, IPL_NONE);
	rw_init(&fs->synclk, IPL_NONE);
	rw_init(&fs->mountlk, IPL_NONE);
	rw_init(&fs->mutlk, IPL_NONE);
	rw_init(&fs->bfreelk, IPL_NONE);

	fs->snapmnt = dump;
	fs->narena = 1;
	fs->sb0 = gefs_getblk(bhd, GBnochk);
	fs->sb1 = gefs_getblk(btl, GBnochk);
	if(fs->sb0 == NULL || fs->sb1 == NULL){
		e = EINVAL;
		goto error2;
	}
	ok1 = gefs_unpacksb(fs, fs->sb0->data, Blksz);
	ok2 = gefs_unpacksb(fs, fs->sb1->data, Blksz);
	if(ok1 == -1)
		printf("unable to load primary superblock: %s\n", errmsg());
	if(ok2 == -1)
		printf("unable to load secondary superblock: %s\n", errmsg());
	if(ok1 == -1 && ok2 == -1){
		printf("no valid superblock\n");
		e = EINVAL;
		goto error2;
	}

	snprintf(dump->name, sizeof(dump->name), "dump");
	dump->ref = 1;
	dump->gen = -1;
	dump->root = &fs->snap;

	if((fs->arenas = emalloc(fs->narena * sizeof(Arena), 1)) == nil){
		e = ENOMEM;
		goto error2;
	}
	for(i = 0; i < fs->narena; i++){
		a = &fs->arenas[i];
		if(loadarena(a, fs->arenabp[i]) != 0){
			e = EIO;
			goto error2;
		}
		a->reserve = a->size / 1024;
		if(a->reserve < 512*KiB)
			a->reserve = 512*KiB;
		if(a->reserve > 8*MiB)
			a->reserve = 8*MiB;
	}
	for(i = 0; i < fs->narena; i++){
		a = &fs->arenas[i];
		//loadlog(a, a->loghd);
	}

	printf("load %s:\n", path);
	printf("\tsnaptree:\t%llx\n", fs->snap.bp.addr);
	printf("\tnarenas:\t%d\n", fs->narena);
	printf("\tfeatures:\t%lld\n", fs->flag);
	printf("\tnextqid:\t%lld\n", fs->nextqid);
	printf("\tlastqgen:\t%lld\n", agetv(&fs->qgen));
	printf("\tnextgen:\t%lld\n", fs->nextgen);
	printf("\tblocksize:\t%lld\n", (vlong)Blksz);
	printf("\tcachesz:\t%lld MiB\n", fs->cmax*Blksz/MiB);

	mp->mnt_data = (void *)fs;
	mp->mnt_flag |= MNT_LOCAL;
	mp->mnt_stat.f_iosize = Blksz;

	return 0;

error2:
	free(fs->arenas, M_TEMP, fs->narena * sizeof(Arena));
	free(fs, M_TEMP, sizeof(Gefs));
	free(dump, M_TEMP, sizeof(Mount));
error1:
	VOP_CLOSE(devvp, FREAD, NOCRED, curproc);
error:
	return e;
}

int
gefs_unmount(struct mount *mp, int mntflags, struct proc *p)
{
	int flags = 0;
	int e;

	printf("gefs_unmount\n");
	if (mntflags & MNT_FORCE)
		flags |= FORCECLOSE;

	if ((e = vflush(mp, NULL, flags)) != 0)
		return e;

	VOP_CLOSE(fs->dev, FREAD|FWRITE, NOCRED, p);
	vrele(fs->dev);

	free(fs->arenas, M_TEMP, fs->narena * sizeof(Arena));
	free(fs, M_TEMP, sizeof(Gefs));
	fs = nil;
	mp->mnt_data = NULL;

	return 0;
}

int
gefs_statfs(struct mount *mp, struct statfs *sbp, struct proc *p)
{
	printf("gefs_statfs\n");
	sbp->f_bsize = Blksz;
	sbp->f_iosize = Blksz;
	sbp->f_blocks = 0;
	sbp->f_bfree = 0;
	sbp->f_bavail = 0;
	sbp->f_files = 0;
	sbp->f_ffree = 0;
	sbp->f_favail = 0;
	copy_statfs_info(sbp, mp);
	return 0;
}

int
gefs_sync(struct mount *mp, int waitfor, int stall, struct ucred *cred, struct proc *p)
{
	printf("gefs_sync: not implemented\n");
	return 0;
}

int
gefs_start(struct mount *mp, int flags, struct proc *p)
{
	return 0;
}

const struct vfsops gefs_vfsops = {
	.vfs_mount	= gefs_mount,
	.vfs_start	= gefs_start,
	.vfs_unmount	= gefs_unmount,
	.vfs_root	= gefs_root,
	.vfs_quotactl	= NULL,
	.vfs_statfs	= gefs_statfs,
	.vfs_sync	= gefs_sync,
	.vfs_vget	= NULL,
	.vfs_fhtovp	= NULL,
	.vfs_vptofh	= NULL,
	.vfs_init	= NULL,
	.vfs_sysctl	= NULL,
	.vfs_checkexp	= NULL,
};
