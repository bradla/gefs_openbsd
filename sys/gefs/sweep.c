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

int
gefs_syncfs(void)
{
	Mount *mnt;
	Blk **h0, **h1, *sb0, *sb1;
	Arena *a;
	Dlist *dl;
	Tree *r;
	int i;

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
//	wrbarrier();
	/*
	 * pass 0: Update all open snapshots, and
	 *  pack the blocks we want to sync. Snap
	 *  while holding the write lock, and then
	 *  wait until all the blocks they point at
	 *  have hit disk; once they're on disk, we
	 *  can take a consistent snapshot.
         */
	dl = emalloc(sizeof(Dlist), 1);
	rw_enter(&fs->mutlk, RW_WRITE);
//	epochstart(id);
//	if(waserror()){
//		free(dl);
//		epochend(id);
//		atomic_add_int_nv(&fs->rdonly, 1);
//		rw_exit(&fs->mutlk);
//		nexterror();
//	}
	tracem("packb");

	for(mnt = agetp(&fs->mounts); mnt != NULL; mnt = mnt->next){
		r = agetp(&mnt->root);
		r = gefs_updatesnap(r, mnt->name, mnt->flag);
		atomic_swap_ptr(&mnt->root, r);
	}

	/*
	 * Now that we've updated the snaps, we can sync the
	 * dlist; the snap tree will not change from here.
	 */
	gefs_dlsync();
	*dl = fs->snapdl;
	fs->snapdl.hd = Zb;
	fs->snapdl.tl = Zb;
	fs->snapdl.logsz = 0;
	fs->snapdl.dirty = 0;
	traceb("syncdl.dl", dl->hd);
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
		gefs_logbarrier(a, agetv(&fs->qgen));
		gefs_flushlog(a);

		h0[i] = gefs_getblk(a->h0, 0);
		h1[i] = gefs_getblk(a->h1, 0);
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
	sb0 = gefs_getblk(fs->sb0, GBnochk);
	sb1 = gefs_getblk(fs->sb1, GBnochk);
	packsb(sb0->data, Blksz, fs);
	packsb(sb1->data, Blksz, fs);
	gefs_finalize(sb0);
	gefs_finalize(sb1);
	fs->snap.dirty = 0;
//	epochend(id);
	rw_exit(&fs->mutlk);
//	poperror();

	/*
	 * pass 1: sync block headers; if we crash here,
	 *  the block footers are consistent, and we can
	 *  use them.
	 */
	tracem("arenas0");
	for(i = 0; i < fs->narena; i++)
		gefs_enqueue(h0[i]);
//	wrbarrier();

	/*
	 * pass 2: sync superblock; we have a consistent
	 * set of block headers, so if we crash, we can
	 * use the loaded block headers; the footers will
	 * get synced after so that we can use them next
	 * time around.
         */
	tracem("supers");
	gefs_enqueue(sb0);
	gefs_enqueue(sb1);
//	wrbarrier();

	/*
	 * pass 3: sync block footers; if we crash here,
	 *  the block headers are consistent, and we can
	 *  use them.
         */
	tracem("arenas1");
	for(i = 0; i < fs->narena; i++)
		gefs_enqueue(h1[i]);

	
	gefs_dropblk(sb0);
	gefs_dropblk(sb1);
	for(i = 0; i < fs->narena; i++){
		gefs_dropblk(h0[i]);
		gefs_dropblk(h1[i]);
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
	gefs_limbo(DFdlist, &dl->limbo);
	rw_exit(&fs->synclk);
	tracem("synced");
//	poperror();
	return 0;
}

void
gefs_freeamsg(Amsg *a)
{
	if(a == NULL)
		return;
	switch(a->op){
	case AOrclose:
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
gefs_snapfs(Amsg *a)
{
	Tree *t, *s, *r;
	Mount *mnt;
	int err, sweep;

	t = NULL;
	r = NULL;
	for(mnt = agetp(&fs->mounts); mnt != NULL; mnt = mnt->next){
		if(strcmp(a->old, mnt->name) != 0)
			continue;
		t = agetp(&mnt->root);
		if(mnt->flag & Lmut){
			t = gefs_updatesnap(t, mnt->name, mnt->flag);
			atomic_swap_ptr(&mnt->root, t);
		}
		atomic_add_int_nv(&t->memref, 1);
		break;
	}
	if(t == NULL && (t = gefs_opensnap(a->old, NULL)) == NULL)
		error(Eexist);
//	if(waserror()){
//		closesnap(t);
//		nexterror();
//	}
	if(a->delete){
		if(mnt != NULL)
			return NULL;
		if((err = gefs_delsnap(t, t->succ, a->old, &sweep)) != 0) {
			gefs_closesnap(t);
			return NULL;
		}
		if (sweep)
			r = t;
		else
			gefs_closesnap(t);
	}else{
		if((s = gefs_opensnap(a->new, NULL)) != NULL){
			gefs_closesnap(s);
			return NULL;
		}
		gefs_tagsnap(t, a->new, a->flag);
		gefs_closesnap(t);
	}
//	poperror();
	return r;
}

static void
gefs_freetree(Bptr rb, vlong pred)
{
	Bptr bp;
	Blk *b;
	Kvp kv;
	int i;

	b = gefs_getblk(rb, 0);
	if(b->type == Tpivot){
		for(i = 0; i < b->nval; i++){
			getval(b, i, &kv);
			bp = unpackbp(kv.v.v, kv.v.nv);
			gefs_freetree(bp, pred);	/* leak b on error() */
			gefs_epochclean();
		}
	}
	if(rb.gen > pred)
		gefs_freeblk(nil, b);
	gefs_dropblk(b);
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
gefs_sweeptree(Tree *t)
{
	char pfx[1];
	vlong gen;
	Scan s;
	Bptr bp;

	pfx[0] = Kdat;
	btnewscan(&s, pfx, 1);
	gen = (t->pred != -1) ? t->pred : t->base;
	btenter(t, &s);
	while(1){
		if(!btnext(&s, &s.kv))
			break;
		bp = unpackbp(s.kv.v.v, s.kv.v.nv);
		if(bp.gen > gen)
			gefs_freebp(nil, bp);
		gefs_epochclean();
	}
	btexit(&s);
	gefs_freetree(t->bp, gen);

	if(gen != -1 && (t = gefs_opentree(gen)) != NULL){
		if(t->nlbl == 0 && t->nref == 0)
			return t;
		gefs_closesnap(t);
	}
	return NULL;
}

void
gefs_setconf(int op, char *snap, char *key, char *val)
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
gefs_sweep(void *p)
{
	char *buf;
	Msg mb[Kvmax/Offksz];
	Bptr bp, nb, *oldhd;
	Tree *t, *n;
	int i, nm, ok, err;
	vlong off;
	Arena *a;
	Amsg *am;
	Blk *b;

	buf = malloc(Kvmax, M_TEMP, M_WAITOK|M_ZERO);
	oldhd = malloc(fs->narena*sizeof(Bptr), M_TEMP, M_WAITOK|M_ZERO);
	while(1){
		am = gefs_chrecv(fs->admchan);
//		if(waserror()){
//			if(am->m != NULL)
//				rerror(am->m, errmsg());
//			continue;
//		}
		switch(am->op){
		case AOsetcfg:
			gefs_setconf(Oinsert, am->snap, am->key, am->val);
			break;
		case AOclrcfg:
			gefs_setconf(Odelete, am->snap, am->key, "");
			break;
		case AOhalt:
			if(!atomic_load_int(&fs->rdonly)){
				atomic_add_int_nv(&fs->rdonly, 1);
				/* cycle through all epochs to clear them.  */
				for(i = 0; i < 3; i++)
					while(!gefs_epochclean())
						/* nothing */;
//				if(waserror()){
//					fprint(2, "halt failed: %s\n", errmsg());
//					break;
//				}
				gefs_syncfs();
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
//			if(waserror()){
//				fprint(2, "sync error: %s\n", errmsg());
//				atomic_add_int_nv(&fs->rdonly, 1);
//				nexterror();
//			}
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
//					if(waserror()){
//						epochend(id);
//						rw_exit(a);
//						nexterror();
//					}
					gefs_compresslog(a);
//					gefs_epochend(id);
//					poperror();
				}
				rw_exit(&a->lk);
				gefs_epochclean();
			}

			gefs_syncfs();	/* oldhd blocks leaked on error() */

			for(i = 0; i < fs->narena; i++){
				for(bp = oldhd[i]; bp.addr != -1; bp = nb){
					rw_enter(&fs->mutlk, RW_WRITE);
//					if(waserror()){
//						rw_exit(&fs->mutlk);
//						nexterror();
//					}
					b = gefs_getblk(bp, 0);
					nb = b->logp;
					gefs_freeblk(nil, b);
					gefs_dropblk(b);
					rw_exit(&fs->mutlk);
//					poperror();
					gefs_epochclean();
				}
			}
Syncout:
			rw_enter(&fs->synclk, RW_WRITE);
			fs->syncrz = 0;
			wakeup(&fs->syncrz);
			rw_exit(&fs->synclk);

//			poperror();
			break;

		case AOsnap:
			tracem("snapreq");
			if(atomic_load_int(&fs->rdonly)){
				printf("snap on read only fs");
				goto Next;
			}
			rw_enter(&fs->mutlk, RW_WRITE);
//			if(waserror()){
//				rw_exit(&fs->mutlk);
//				nexterror();
//			}
			if ((t = gefs_snapfs(am)) == NULL)
				panic("FIXME snap");
			rw_exit(&fs->mutlk);
//			poperror();

			while(t != NULL){
				gefs_syncfs();	/* t leaked on error() */
				n = gefs_sweeptree(t);
				gefs_closesnap(t);
				if(n == NULL)
					break;
				t = n;
				ok = 0;
				if(n->nref == 0 && n->nlbl == 0){
					rw_enter(&fs->mutlk, RW_WRITE);
					if((err = gefs_delsnap(n, n->succ, NULL, &ok)) != 0)
						panic("FIXME snap");
					rw_exit(&fs->mutlk);
				}
				if(!ok){
					gefs_closesnap(n);
					break;
				}
			}
			break;

		case AOrclose:
			if(atomic_load_int(&fs->rdonly)){
				printf("rclose on read only fs");
				goto Next;
			}
			nm = 0;
			mb[nm].op = Odelete;
			mb[nm].p.k.k = am->dent->k.k;
			mb[nm].p.k.nk = am->dent->k.nk;
			mb[nm].p.v.nv = 0;
			nm++;
			if(am->dent->d.qid.type & GEFS_QTDIR){
				packsuper(buf, Kvmax, am->qpath);
				mb[nm].op = Oclobber;
				mb[nm].p.k.k = buf;
				mb[nm].p.k.nk = Upksz;
				mb[nm].p.v.nv = 0;
				nm++;
			}
			rw_enter(&fs->mutlk, RW_WRITE);
//			if(waserror()){
//				rw_exit(&fs->mutlk);
//				fprint(2, "%s", errmsg());
//				goto Next;
//			}
			gefs_upsert(am->mnt, mb, nm);
			rw_exit(&fs->mutlk);
//			poperror();
			/* fallthrough */
		case AOclear:
			if(atomic_load_int(&fs->rdonly)){
				printf("clear on read only fs\n");
				goto Next;
			}
			tracem("bgclear");
//			if(waserror()){
//				fprint(2, "clear file %llx: %s\n", am->qpath, errmsg());
//				atomic_add_int_nv(&fs->rdonly, 1);
//				break;
//			}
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
//					if(waserror()){
//						rw_exit(&fs->mutlk);
//						nexterror();
//					}
					gefs_upsert(am->mnt, mb, nm);
					rw_exit(&fs->mutlk);
//					poperror();
					gefs_epochclean();
					nm = 0;
				}
			}
			if(am->dent != NULL){
				rw_enter(&fs->mutlk, RW_WRITE);
				am->dent->trunc--;
				wakeup(&am->dent->truncrz);
				rw_exit(&fs->mutlk);
			}
//			poperror();
			break;
		}
Next:
//		poperror();
//		if(am->m != NULL){
//			switch(am->m->type){
//			case Twstat:
//				r.type = Rwstat;
//				break;
//			case Twrite:
//				r.type = Rwrite;
//				r.count = am->m->count;
//				break;
//			default:
//				abort();
//			}
//			respond(am->m, &r);
//		}
//		assert(estacksz() == 0);
		gefs_freeamsg(am);
	}
}

void
gefs_snapmsg(char *old, char *new)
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
gefs_timedsnap(char *name, Cron *c, struct timespec *now)
{
	char *p, *e;

	if(c->div == 0 || c->cnt == 0)
		return;
	if(now->tv_sec/c->div == c->last/c->div)
		return;

	if(c->cnt > 0 && c->lbl[c->i][0] != 0)
		gefs_snapmsg(c->lbl[c->i], NULL);
	p = c->lbl[c->i];
	e = p + sizeof(c->lbl[c->i]);
	c->i = (c->cnt > 0) ? (c->i+1) % c->cnt : 0;
	snprintf(c->lbl[c->i], sizeof( c->lbl[c->i]),
		"%s@%s.%lld",
		name, c->tag,
		now->tv_sec);
	gefs_snapmsg(name, p);
	c->last = now->tv_sec;
}

void
gefs_runtasks(void *p)
{
	struct timespec now;
	Mount *mnt;
	Amsg *am;
	int i;

	while(1){
		tsleep_nsec(&now, IPL_NONE, "gefs-tasks", SEC_TO_NSEC(5));
		if(atomic_load_int(&fs->rdonly))
			continue;
//		if(waserror()){
//			fprint(2, "task error: %s\n", errmsg());
//			continue;
//		}
		nanotime(&now);
		am = malloc(sizeof(Amsg), M_TEMP, M_WAITOK|M_ZERO);
		am->op = AOsync;
		gefs_chsend(fs->admchan, am);

		for(mnt = agetp(&fs->mounts); mnt != NULL; mnt = mnt->next){
			if(!(mnt->flag & Lmut))
				continue;
			for(i = 0; i < nelem(mnt->cron); i++)
				gefs_timedsnap(mnt->name, &mnt->cron[i], &now);
		}
//		poperror();
	}
}
