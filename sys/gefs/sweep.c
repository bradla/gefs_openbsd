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
#include <sys/kthread.h>

#include "u.h"
#include "avl.h"

#include "dat.h"
#include "fns.h"

void
gefs_wrbarrier(Gefs *fs)
{
	tracev("barrier", agetv(&fs->qgen));
	fs->qgen++;
}

int
gefs_syncfs(Gefs *fs)
{
	Mount *mnt;
	Blk **h0, **h1, *sb0, *sb1;
	Arena *a;
	Dlist *sdl, ddl;
	Tree *r;
	int i, err;

	rw_enter(&fs->synclk, RW_WRITE);
//	if(waserror()){
//		fprint(2, "failed to sync: %s\n", errmsg());
//		atomic_add_int_nv(&fs->rdonly, 1);
//		rw_exit(&fs->synclk);
//		nexterror();
//	}

	/*
	 * Wait for data that we're syncing to hit disk
	 */
	tracem("flush1");
	gefs_wrbarrier(fs);
	/*
	 * pass 0: Update all open snapshots, and
	 *  pack the blocks we want to sync. Snap
	 *  while holding the write lock, and then
	 *  wait until all the blocks they point at
	 *  have hit disk; once they're on disk, we
	 *  can take a consistent snapshot.
         */
	sdl = emalloc(sizeof(Dlist), 1);
	rw_enter(&fs->mutlk, RW_WRITE);
//	if(waserror()){
//		free(sdl);
//		epochend(id);
//		atomic_add_int_nv(&fs->rdonly, 1);
//		rw_exit(&fs->mutlk);
//		nexterror();
//	}
	tracem("packb");

	for(mnt = agetp(&fs->mounts); mnt != NULL; mnt = mnt->next){
		r = agetp(&mnt->root);
		r = gefs_updatesnap(fs, r, mnt->name, mnt->flag);
		atomic_swap_ptr(&mnt->root, r);
	}

	/*
	 * Now that we've updated the snaps, we can sync the
	 * dlist; the snap tree will not change from here.
	 */
	gefs_dlsync(fs);
	*sdl = fs->snapdl;
	ddl = fs->dropdl;
	fs->snapdl.hd = Zb;
	fs->snapdl.tl = Zb;
	fs->snapdl.logsz = 0;
	fs->snapdl.dirty = 0;
	fs->dropdl.hd = Zb;
	fs->dropdl.tl = Zb;
	traceb("syncdl.dl", sdl->hd);
	traceb("dropdl.dl", ddl->hd);
	traceb("syncdl.rb", fs->snap.bp);
	h0 = malloc(fs->narena * sizeof(Blk*), M_TEMP, M_WAITOK);
	h1 = malloc(fs->narena * sizeof(Blk*), M_TEMP, M_WAITOK);
	for(i = 0; i < fs->narena; i++){
		a = &fs->arenas[i];
		rw_enter(&a->lk, RW_WRITE);
		/*
		 * because the log uses preallocated
		 * blocks, we need to write the log
		 * block out synchronously, or it may
		 * get reused.
		 */
		gefs_logbarrier(fs, a, agetv(&fs->qgen));
		gefs_flushlog(fs, a);

		if ((h0[i] = gefs_getblk(fs, a->h0, 0, &err)) == NULL){
			rw_exit(&a->lk);	/* Error only drops mutlk */
			goto Error;
		}
		if ((h1[i] = gefs_getblk(fs, a->h1, 0, &err)) == NULL){
			rw_exit(&a->lk);
			goto Error;
		}
		packarena(h0[i]->data, Blksz, a);
		packarena(h1[i]->data, Blksz, a);
		gefs_finalize(h0[i]);
		gefs_finalize(h1[i]);
		a->h0 = h0[i]->bp;
		a->h1 = h1[i]->bp;
		fs->arenabp[i] = h0[i]->bp;
		rw_exit(&a->lk);
	}
	assert(fs->snapdl.hd.addr == -1);
	traceb("packsb.rb", fs->snap.bp);
	if ((sb0 = gefs_getblk(fs, fs->sb0, GBnochk, &err)) == NULL)
		goto Error;
	if ((sb1 = gefs_getblk(fs, fs->sb1, GBnochk, &err)) == NULL)
		goto Error;
	packsb(sb0->data, Blksz, fs);
	packsb(sb1->data, Blksz, fs);
	gefs_finalize(sb0);
	gefs_finalize(sb1);
	fs->snap.dirty = 0;
	rw_exit(&fs->mutlk);
//	poperror();

	/*
	 * pass 1: sync block headers; if we crash here,
	 *  the block footers are consistent, and we can
	 *  use them.
	 */
	tracem("arenas0");
	for(i = 0; i < fs->narena; i++)
		gefs_enqueue(fs, h0[i]);
	gefs_wrbarrier(fs);

	/*
	 * pass 2: sync superblock; we have a consistent
	 * set of block headers, so if we crash, we can
	 * use the loaded block headers; the footers will
	 * get synced after so that we can use them next
	 * time around.
         */
	tracem("supers");
	gefs_enqueue(fs, sb0);
	gefs_enqueue(fs, sb1);
	gefs_wrbarrier(fs);

	/*
	 * pass 3: sync block footers; if we crash here,
	 *  the block headers are consistent, and we can
	 *  use them.
         */
	tracem("arenas1");
	for(i = 0; i < fs->narena; i++)
		gefs_enqueue(fs, h1[i]);

	
	gefs_dropblk(fs, sb0);
	gefs_dropblk(fs, sb1);
	for(i = 0; i < fs->narena; i++){
		gefs_dropblk(fs, h0[i]);
		gefs_dropblk(fs, h1[i]);
	}
	free(h0, M_TEMP, fs->narena * sizeof(Blk*));
	free(h1, M_TEMP, fs->narena * sizeof(Blk*));

	/*
	 * Pass 4: clean up the old snap tree's deadlist.
	 * we need to wait for all the new data to hit disk
	 * before we can free anything, otherwise it gets
	 * clobbered.
	 */
	tracem("snapdl");
//	wrwait();
	gefs_freedl(fs, &ddl, 0);
	gefs_limbo(fs, DFdlist, &sdl->limbo);
	rw_exit(&fs->synclk);
	tracem("synced");
//	poperror();
	return 0;
Error:
	/* every goto Error happens with both held (cf. 9front's waserror) */
	rw_exit(&fs->mutlk);
	rw_exit(&fs->synclk);
	return err;
}

void
gefs_freeamsg(Amsg *a)
{
	if(a == NULL)
		return;
	switch(a->op){
	case AOclear:
		gefs_clunkdent(a->mnt, a->dent);
		gefs_clunkmount(a->mnt);
		break;
	}
	free(a, M_TEMP, sizeof(Amsg));
}

/*
 * Adds or removes a labelled snapshot; if the tree
 * needs to be cleaned up outside of the epoch, it
 * is returned, otherwise snapfs returns NULL.
 */
Tree*
gefs_snapfs(Gefs *fs, Amsg *a, int *err)
{
	Tree *t, *s, *r;
	Mount *mnt;
	int sweep;

	t = NULL;
	r = NULL;
	for(mnt = agetp(&fs->mounts); mnt != NULL; mnt = mnt->next){
		if(strcmp(a->old, mnt->name) != 0)
			continue;
		t = agetp(&mnt->root);
		if(mnt->flag & Lmut){
			t = gefs_updatesnap(fs, t, mnt->name, mnt->flag);
			atomic_swap_ptr(&mnt->root, t);
		}
		atomic_add_int_nv(&t->memref, 1);
		break;
	}
	if(t == NULL && (t = gefs_opensnap(fs, a->old, NULL)) == NULL){
		*err = EEXIST;
		return NULL;
	}
	if(a->delete){
		if(mnt != NULL)
			return NULL;
		*err = gefs_delsnap(fs, t, t->succ, a->old, &sweep);
		if (*err == 0 && sweep)
			r = t;
	}else{
		if((s = gefs_opensnap(fs, a->new, NULL)) != NULL){
			gefs_closesnap(fs, s);
			return NULL;
		}
		*err = gefs_tagsnap(fs, t, a->new, a->flag);
	}
	gefs_closesnap(fs, t);
	return r;
}

int
gefs_freetree(Gefs *fs, Bptr rb, vlong pred)
{
	int i, err;
	Bptr bp;
	Blk *b;
	Kvp kv;

	if ((b = gefs_getblk(fs, rb, 0, &err)) == NULL)
		return err;
	if(b->type == Tpivot){
		for(i = 0; i < b->nval; i++){
			getval(b, i, &kv);
			bp = unpackbp(kv.v.v, kv.v.nv);
			if ((err = gefs_freetree(fs, bp, pred)) != 0)
				return err;	/* leak b on error() */
			gefs_epochclean(fs);
		}
	}
	if(rb.gen > pred)
		gefs_freeblk(fs, nil, b);
	gefs_dropblk(fs, b);
	return 0;
}

/*
 * Here, we clean epochs frequently, but we run outside of
 * an epoch; this is because the caller of this function
 * has already waited for an epoch to tick over, there's
 * nobody that can be accessing the tree other than us,
 * and we just need to keep the limbo list short.
 *
 * Because this is the last reference to the tree, we don't
 * need to hold the mutlk, other than when we free or kill
 * blocks via gefs_epochclean.
 */
Tree*
gefs_sweeptree(Gefs *fs, Tree *t)
{
	char pfx[1];
	vlong gen;
	int err;
	Scan s;
	Bptr bp;

	pfx[0] = Kdat;
	gefs_btnewscan(&s, pfx, 1);
	gen = (t->pred != -1) ? t->pred : t->base;
	gefs_btenter(fs, t, &s);
	while(1){
		if(!gefs_btnext(fs, &s, &s.kv, &err))
			break;
		bp = unpackbp(s.kv.v.v, s.kv.v.nv);
		if(bp.gen > gen)
			gefs_freebp(fs, nil, bp);
		gefs_epochclean(fs);
	}
	if (err != 0)
		panic("sweeptree");
	gefs_btexit(fs, &s);
	if (gefs_freetree(fs, t->bp, gen) != 0)
		panic("freetree");

	if(gen != -1 && (t = gefs_opentree(fs, gen)) != NULL){
		if(t->nlbl == 0 && t->nref == 0)
			return t;
		gefs_closesnap(fs, t);
	}
	return NULL;
}

void
gefs_setconf(Gefs *fs, int op, char *snap, char *key, char *val)
{
#ifdef NOTYET
	char kbuf[128], xbuf[Kvmax];
	Mount *mnt;
	Tree *t;
	Msg m;
	Kvp x;

	mnt = NULL;
	t = &fs->snap;
	if(waserror()){
		fprint(2, "error setting config: %s\n", errmsg());
		return;
	}
	if(snap[0] != 0){
		mnt = getmount(snap);
		t = agetp(&mnt->root);
		if((mnt->flag & Lmut) == 0)
			error(Eperm);
	}
	kbuf[0] = Kconf;
	strecpy(kbuf+1, kbuf+sizeof(kbuf), key);
	m.op = op;
	m.k = kbuf;
	m.nk = strlen(key)+1;
	m.v = val;
	m.nv = strlen(val);
	rw_enter(&fs->mutlk, RW_WRITE);
	if(!waserror()){
		if(op == Oinsert || btlookup(t, &m, &x, xbuf, sizeof(xbuf)))
			btupsert(t, &m, 1);
		else
			fprint(2, "%s: no key %s\n", (op == Oinsert) ? "set" : "clr", key);
		poperror();
	}else
		fprint(2, "error setting config: %s\n", errmsg());
	rw_exit(&fs->mutlk);
	sync();
	if(mnt != NULL)
		clunkmount(mnt);
	poperror();
#endif
}

void
gefs_sweep(void *p_)
{
	char *buf;
	Msg mb[Kvmax/Offksz];
	Bptr bp, nb, *oldhd;
	Tree *t, *n;
	int i, nm, ok, err;
	vlong off;
	Gefs *fs;
	Arena *a;
	Amsg *am;
	Blk *b;

	err = 0;
	fs = p_;
	buf = malloc(Kvmax, M_TEMP, M_WAITOK|M_ZERO);
	oldhd = malloc(fs->narena*sizeof(Bptr), M_TEMP, M_WAITOK|M_ZERO);
	while(1){
		am = gefs_chrecv(fs->admchan);
		if(0){
Recover:
			err = 0;
// XXX: do we have deferred ops? how do we signal failure?
//			if(am->m != NULL)
//				rerror(am->m, errmsg());
			gefs_freeamsg(am);
			continue;
		}
		switch(am->op){
		case AOsetcfg:
			gefs_setconf(fs, Oinsert, am->snap, am->key, am->val);
			break;
		case AOclrcfg:
			gefs_setconf(fs, Odelete, am->snap, am->key, "");
			break;
		case AOhalt:
			if(!atomic_load_int(&fs->rdonly)){
				atomic_add_int_nv(&fs->rdonly, 1);
				/* cycle through all epochs to clear them.  */
				for(i = 0; i < 3; i++)
					while(!gefs_epochclean(fs))
						/* nothing */;
				if (gefs_syncfs(fs) != 0)
					panic("halt");
			}
			printf("gefs: ending\n");
			rw_enter(&fs->quitlk, RW_WRITE);
			fs->quitrz = 0;
			wakeup(&fs->quitrz);
			rw_exit(&fs->quitlk);
			kthread_exit(0);
			break;
		case AOsync:
			tracem("syncreq");
			if(!fs->snap.dirty || atomic_load_int(&fs->rdonly))
				goto Syncout;
			for(i = 0; i < fs->narena; i++){
				a = &fs->arenas[i];
				oldhd[i].addr = -1;
				oldhd[i].hash = -1;
				oldhd[i].gen = -1;
				rw_enter(&a->lk, RW_WRITE);
				/*
				 * arbitrary heuristic -- try compressing
				 * when the log doubles in size.
				 */
				if(a->nlog >= 2*a->lastlogsz){
					oldhd[i] = a->loghd;
//					epochstart(id);
					err = gefs_compresslog(fs, a);
//					gefs_epochend(id);
					if (err != 0) {
						printf("sync error: %d\n", err);
						atomic_add_int_nv(&fs->rdonly, 1);
						rw_exit(&a->lk);
						goto Syncout;
					}
				}
				rw_exit(&a->lk);
				gefs_epochclean(fs);
			}

			if ((err = gefs_syncfs(fs)) != 0) {	/* oldhd blocks leaked on error() */
				atomic_add_int_nv(&fs->rdonly, 1);
				printf("sync error: %d\n", err);
				goto Syncout;
			}

			for(i = 0; i < fs->narena; i++){
				for(bp = oldhd[i]; bp.addr != -1; bp = nb){
					rw_enter(&fs->mutlk, RW_WRITE);
					if ((b = gefs_getblk(fs, bp, 0, &err)) == NULL) {
						rw_exit(&fs->mutlk);
						goto Syncout;
					}
					nb = b->logp;
					gefs_freeblk(fs, nil, b);
					gefs_dropblk(fs, b);
					rw_exit(&fs->mutlk);
					gefs_epochclean(fs);
				}
			}
Syncout:
			rw_enter(&fs->synclk, RW_WRITE);
			fs->syncrz = err;
			wakeup(&fs->syncrz);
			rw_exit(&fs->synclk);
			if(err != 0)
				goto Recover;
			break;

		case AOsnap:
			tracem("snapreq");
			if(atomic_load_int(&fs->rdonly)){
				printf("snap on read only fs");
				goto Next;
			}
			rw_enter(&fs->mutlk, RW_WRITE);
			t = gefs_snapfs(fs, am, &err);
			if (err != 0 && err != EEXIST) {
				atomic_add_int_nv(&fs->rdonly, 1);
				rw_exit(&fs->mutlk);
				goto Recover;
			}
			rw_exit(&fs->mutlk);

			while(t != NULL){
				if ((err = gefs_syncfs(fs)) != 0) {
					atomic_add_int_nv(&fs->rdonly, 1);
					goto Recover;	/* t leaked on error() */
				}
				n = gefs_sweeptree(fs, t);
				gefs_closesnap(fs, t);
				if(n == NULL)
					break;
				t = n;
				ok = 0;
				if(n->nref == 0 && n->nlbl == 0){
					rw_enter(&fs->mutlk, RW_WRITE);
					if((err = gefs_delsnap(fs, n, n->succ, NULL, &ok)) != 0)
						panic("FIXME snap");
					rw_exit(&fs->mutlk);
				}
				if(!ok){
					gefs_closesnap(fs, n);
					break;
				}
			}
			break;

		case AOclear:
			if(atomic_load_int(&fs->rdonly)){
				printf("clear on read only fs\n");
				goto Next;
			}
			tracem("bgclear");
			gefs_nfreeb = gefs_nkillb = gefs_nleak = 0;	/* debug: at start */
			fs->snap.dirty = 1;
			nm = 0;
			for(off = am->off; off < am->end; off += Blksz){
				mb[nm].op = Oclearb;
				mb[nm].p.k.k = buf + Offksz * nm;
				mb[nm].p.k.nk = Offksz;
				mb[nm].p.k.k[0] = Kdat;
				PACK64(mb[nm].p.k.k+1, am->qpath);
				PACK64(mb[nm].p.k.k+9, off);
				mb[nm].p.v.v = NULL;
				mb[nm].p.v.nv = 0;
				if(++nm >= nelem(mb) || off + Blksz >= am->end){
					rw_enter(&fs->mutlk, RW_WRITE);
					err = gefs_upsert(am->mnt, mb, nm);
					rw_exit(&fs->mutlk);
					gefs_epochclean(fs);
					nm = 0;
					if (err != 0) {
						printf("clear file %llx: %d\n", am->qpath, err);
						atomic_add_int_nv(&fs->rdonly, 1);
						goto Recover;
					}
				}
			}
			if(am->dent != NULL){
				rw_enter(&fs->mutlk, RW_WRITE);
				am->dent->trunc--;
				wakeup(&am->dent->truncrz);
				rw_exit(&fs->mutlk);
			}
			gefs_nfreeb = gefs_nkillb = gefs_nleak = 0;	/* at start */
			break;
		}
Next:
		if(am->rz != NULL){
			rw_enter(&fs->mutlk, RW_WRITE);
			wakeup(am->rz);
			rw_exit(&fs->mutlk);
		}
		gefs_freeamsg(am);
	}
}

void
gefs_snapmsg(Gefs *fs, char *old, char *new)
{
	Amsg *am;

	am = malloc(sizeof(Amsg), M_TEMP, M_WAITOK|M_ZERO);
	am->op = AOsnap;
	strlcpy(am->old, old, sizeof(am->old));
	if(new == NULL)
		am->delete = 1;
	else
		strlcpy(am->new, new, sizeof(am->new));
	gefs_chsend(fs->admchan, am);
}

static void
gefs_timedsnap(Gefs *fs, char *name, Cron *c, struct timespec *now)
{
	char *p, *e;

	if(c->div == 0 || c->cnt == 0)
		return;
	if(now->tv_sec/c->div == c->last/c->div)
		return;

	if(c->cnt > 0 && c->lbl[c->i][0] != 0)
		gefs_snapmsg(fs, c->lbl[c->i], NULL);
	p = c->lbl[c->i];
	e = p + sizeof(c->lbl[c->i]);
	c->i = (c->cnt > 0) ? (c->i+1) % c->cnt : 0;
	snprintf(c->lbl[c->i], sizeof( c->lbl[c->i]),
		"%s@%s.%lld",
		name, c->tag,
		now->tv_sec);
	gefs_snapmsg(fs, name, p);
	c->last = now->tv_sec;
}

void
gefs_runtasks(void *p)
{
	struct timespec now;
	Mount *mnt;
	Gefs *fs;
	Amsg *am;
	int i;

	fs = p;
	while(1){
		tsleep_nsec(&now, IPL_NONE, "gefs-tasks", SEC_TO_NSEC(5));
		if(atomic_load_int(&fs->rdonly))
			continue;
		nanotime(&now);
		am = malloc(sizeof(Amsg), M_TEMP, M_WAITOK|M_ZERO);
		am->op = AOsync;
		gefs_chsend(fs->admchan, am);

		for(mnt = agetp(&fs->mounts); mnt != NULL; mnt = mnt->next){
			if(!(mnt->flag & Lmut))
				continue;
			for(i = 0; i < nelem(mnt->cron); i++)
				gefs_timedsnap(fs, mnt->name, &mnt->cron[i], &now);
		}
	}
}
