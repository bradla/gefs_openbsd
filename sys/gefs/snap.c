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

static void
dlflush(Dlist *dl)
{
	char kvbuf[512];
	Msg m;

	if(!dl->dirty)
		return;
	traceb("dlflush", dl->ins->bp);
	if(dl->tl.addr == dl->hd.addr)
		dl->tl = dl->hd;
//	gefs_enqueue(dl->ins);
//	dropblk(dl->ins);
	dl->dirty = 0;
	/* special case: the snap dlist has gen -1, skip it */
	if(dl->gen != -1){
		m.op = Oinsert;
		dlist2kv(dl, &m.p, kvbuf, sizeof(kvbuf));
		gefs_btupsert(&fs->snap, &m, 1);
	}
}

static void
dlcachedel(Dlist *dl, int hdel)
{
	uint h;
	Dlist *d, **p;

	h = gefs_ihash(dl->gen) ^ gefs_ihash(dl->bgen);
	if(hdel){
		p = &fs->dlcache[h % fs->dlcmax];
		for(d = *p; d != nil; d = d->chain){
			if(d->gen == dl->gen && d->bgen == dl->bgen)
				break;
			p = &d->chain;
		}
		if(d != nil)
			*p  = d->chain;
	}
	if(dl == fs->dlhead)
		fs->dlhead = dl->cnext;
	if(dl == fs->dltail)
		fs->dltail = dl->cprev;
	if(dl->cnext != nil)
		dl->cnext->cprev = dl->cprev;
	if(dl->cprev != nil)
		dl->cprev->cnext = dl->cnext;
	dl->cnext = nil;
	dl->cprev = nil;
}

static Dlist*
dlcacheget(vlong gen, vlong bgen)
{
	Dlist *dl;
	uint h;

	h = gefs_ihash(gen) ^ gefs_ihash(bgen);
	for(dl = fs->dlcache[h % fs->dlcmax]; dl != nil; dl = dl->chain)
		if(dl->gen == gen && dl->bgen == bgen)
			break;
	if(dl != nil)
		dlcachedel(dl, 0);
	return dl;
}


static Dlist*
getdl(vlong gen, vlong bgen)
{
	char kbuf[Dlksz], kvbuf[Dlkvpsz];
	Dlist *dl, **p;
	uint h;
	Msg m;
	Kvp kv;
	Key k;

	if((dl = dlcacheget(gen, bgen)) != nil)
		return dl;
	dl = emalloc(sizeof(Dlist), 1);
	fs->dlcount++;
	kbuf[0] = Kdlist;
	PACK64(kbuf+1, gen);
	PACK64(kbuf+9, bgen);
	k.k = kbuf;
	k.nk = sizeof(kbuf);

	/* load up existing dlist */
	if(btlookup(&fs->snap, &k, &kv, kvbuf, sizeof(kvbuf)) == 0){
		kv2dlist(&kv, dl);
		goto Found;
	}

	/* create a new one if it didn't exist */
	dl->gen = gen;
	dl->bgen = bgen;
	dl->hd = Zb;
	dl->tl = Zb;
	dl->dirty = 0;
//	dl->ins = nil;

	m.op = Oinsert;
	dlist2kv(dl, &m.p, kvbuf, sizeof(kvbuf));
	gefs_btupsert(&fs->snap, &m, 1);
Found:
//	poperror();
	h = gefs_ihash(gen) ^ gefs_ihash(bgen);
	p = &fs->dlcache[h % fs->dlcmax];
	dl->chain = *p;
	*p = dl;
	return dl;
}

void
putdl(Dlist *dl)
{
	Dlist *dt;

	if(dl->gen == -1)
		return;
	dlcachedel(dl, 0);
	while(fs->dlcount >= fs->dlcmax && (dt = fs->dltail) != nil){
		fs->dlcount--;
		dlcachedel(dt, 1);
		dlflush(dt);
		assert(!dt->dirty);
		free(dt, M_TEMP, sizeof(Dlist));
	}

	dl->cprev = nil;
	dl->cnext = fs->dlhead;
	if(fs->dltail == nil)
		fs->dltail = dl;
	if(fs->dlhead != nil)
		fs->dlhead->cprev = dl;
	fs->dlhead = dl;
}

void
gefs_freedl(Dlist *dl)
{
//	Arena *a;
	Qent qe;
	Bptr bp;
	Blk *b;
	char *p;
	int done;

	bp = dl->hd;
	done = 0;
	while(bp.addr != -1 && !done){
		b = gefs_getblk(bp, 0);
		for(p = b->data; p != b->data+b->logsz; p += 8){
			qe.op = Qfree;
			qe.bp.addr = UNPACK64(p);
			qe.bp.hash = -1;
			qe.bp.gen = -1;
			qe.b = nil;
//			a = getarena(qe.bp.addr);
//			qput(a->sync, qe);
			traceb("dlclear", qe.bp);
		}
		done = (bp.addr == dl->tl.addr);
		bp = b->logp;
		qe.op = Qfree;
		qe.bp = b->bp;
		qe.b = nil;
//		a = getarena(qe.bp.addr);
//		qput(a->sync, qe);
		traceb("dlfreeb", qe.bp);
		gefs_dropblk(b);
	}
}


static void
gefs_splicedl(Dlist *d, Dlist *m)
{
	Blk *b;

	/*
	 * If the dest dlist didn't exist,
	 * just move the merge dlist over
	 * and be done with it, otherwise
	 * chain onto the existing dlist
	 * tail.
	 */
	assert(d != m);
	if(m->hd.addr == -1)
		return;
	if(d->hd.addr == -1){
		assert(!d->dirty);
		d->hd = m->hd;
		d->tl = m->tl;
	}else{
//		if(m->dirty){
//			gefs_enqueue(m->ins);
//			dropblk(m->ins);
//		}
		b = gefs_getblk(d->tl, 0);
		gefs_setflag(b, Bdirty, 0);
		b->logp = m->hd;
		d->tl = m->tl;
		assert(d->hd.addr != m->hd.addr);
		/* dlflush writes the tail, so we shouldn't */
//		if(b->bp.addr != dl->hd.addr){
//			gefs_finalize(b);
//			gefs_syncblk(b);
//		}
		gefs_dropblk(b);
	}
}

static void
gefs_mergedl(vlong merge, vlong gen, vlong bgen)
{
	char *buf_;
	Dlist *d, *m;
	Msg msg[2];

	buf_ = malloc(2*Kvmax, M_TEMP, M_WAITOK|M_ZERO);
	d = getdl(merge, bgen);
	m = getdl(gen, bgen);
	gefs_splicedl(d, m);
	msg[0].op = Odelete;
	dlist2kv(m, &msg[0].p, buf_, Kvmax);
	msg[1].op = Oinsert;
	dlist2kv(d, &msg[1].p, buf_+Kvmax, Kvmax);
//	if(waserror()){
//		putdl(m);
//		putdl(d);
//		nexterror();
//	}
	gefs_btupsert(&fs->snap, msg, 2);
	free(buf_, M_TEMP, 2*Kvmax);
//	poperror();
	putdl(m);
	putdl(d);
}

/*
 * Reclaims a deadlist after the next superblock
 * commit.
 */
static void
gefs_deferdl(vlong gen, vlong bgen)
{
	char *buf_;
	Dlist *d;
	Msg m;

	buf_ = malloc(Kvmax, M_TEMP, M_WAITOK|M_ZERO);
	d = getdl(gen, bgen);
	m.op = Odelete;
	dlist2kv(d, &m.p, buf_, Kvmax);
	gefs_btupsert(&fs->snap, &m, 1);
	free(buf_, M_TEMP, Kvmax);
	assert(!d->dirty);
	dlcachedel(d, 1);
	fs->dlcount--;
	gefs_splicedl(&fs->snapdl, d);
	free(d, M_TEMP, sizeof(Dlist));
}


static void
reclaimblocks(vlong gen, vlong succ, vlong prev)
{
	char pfx[9];
	Dlist dl;
	Scan s;

	pfx[0] = Kdlist;
	PACK64(pfx+1, gen);
	btnewscan(&s, pfx, sizeof(pfx));
	btenter(&fs->snap, &s);
	while(1){
		if(!btnext(&s, &s.kv))
			break;
		kv2dlist(&s.kv, &dl);
//		if(waserror()){
//			btexit(&s);
//			nexterror();
//		}
		if(succ != -1 && dl.bgen <= prev)
			gefs_mergedl(succ, dl.gen, dl.bgen);
		else if(dl.bgen <= prev)
			gefs_mergedl(prev, dl.gen, dl.bgen);
		else
			gefs_deferdl(dl.gen, dl.bgen);
//		poperror();
	}
	btexit(&s);
	if(succ != -1){
		pfx[0] = Kdlist;
		PACK64(pfx+1, succ);
		btnewscan(&s, pfx, sizeof(pfx));
		btenter(&fs->snap, &s);
		while(1){
			if(!btnext(&s, &s.kv))
				break;
			kv2dlist(&s.kv, &dl);
			if(dl.bgen <= prev)
				continue;
//			if(waserror()){
//				btexit(&s);
//				nexterror();
//			}
			gefs_deferdl(dl.gen, dl.bgen);
//			poperror();
		}
		btexit(&s);
	}
}

/*
 * Removes a label from a snapshot, allowing
 * it to be reclaimed if it is not a direct
 * predecessor of more than one other snapshot.
 *
 * If it has one successor and no label, then
 * it will be merged with that successor.
 * Returns 1 if we need to sweep the tree
 *
 * Must be called with mntlock held for r
 */
int
gefs_delsnap(Tree *t, vlong succ, char *name)
{
	char *p, *e, *buf_;
	int nm, del;
	Mount *mnt;
	Tree *r;
	Msg m[4];

	nm = 0;
	del = 0;
	buf_ = malloc(4*Kvmax, M_TEMP, M_WAITOK|M_ZERO);
	p = buf_;
	e = buf_ + 4*Kvmax;
	if(name != nil){
		if(strcmp(name, "dump") == 0
		|| strcmp(name, "empty") == 0
		|| strcmp(name, "adm") == 0)
			error(Esnapr);

		m[nm].op = Odelete;
		m[nm].p.k.k = p;
		p = packlbl(p, e - p, name);
		m[nm].p.k.nk = p - m[nm].p.k.k;
		m[nm].p.v.v = nil;
		m[nm].p.v.nv = 0;
		t->nlbl--;
		nm++;
	}
 
	if(t->nlbl == 0 && t->nref == 0){
		del = 1;
		if(t->pred != -1){
			m[nm].op = Orelink;
			p = retag2kv(t->pred, succ, 0, 0, &m[nm].p, p, e - p);
			nm++;
		}
		if(t->succ != -1){
			m[nm].op = Oreprev;
			p = retag2kv(t->succ, t->pred, 0, 0, &m[nm].p, p, e - p);
			nm++;
		}
		if(t->pred == -1 && succ == -1){
			m[nm].op = Oincref;
			p = retag2kv(t->base, -1, 0, -1, &m[nm].p, p, e - p);
			nm++;
		}
		m[nm].op = Odelete;
		m[nm].p.k.k = p;
		p = packsnap(p, e - p, t->gen);
		m[nm].p.k.nk = p - m[nm].p.k.k;
		m[nm].p.v.v = nil;
		m[nm].p.v.nv = 0;
		nm++;
	}else{
		assert(name != nil);
		m[nm].op = Orelink;
		p = retag2kv(t->gen, t->succ, -1, 0, &m[nm].p, p, e - p);
		nm++;
	}
	assert(nm <= nelem(m));
	gefs_dlsync();
	gefs_btupsert(&fs->snap, m, nm);
	free(buf_, M_TEMP, 4*Kvmax);
	if(del){
		reclaimblocks(t->gen, succ, t->pred);
		for(mnt = agetp(&fs->mounts); mnt != nil; mnt = mnt->next){
			r = agetp(&mnt->root);
			if(r->gen == t->succ)
				r->pred = t->pred;
			if(r->gen == t->pred)
				r->succ = succ;
		}
	}
	return del && succ == -1;
}

/*
 * Attaches a label to a tree, incrementing
 * its reference count. This labelled snapshot
 * will show up in the dump.
 */
void
gefs_tagsnap(Tree *t, char *name, int flg)
{
	char *p, buf[3][Keymax]; // FIXME: size
	Tree n, c;
	Msg m[3];
	Kvp kv;
	Key k;
	int i;

	if(strcmp(name, "dump") == 0
	|| strcmp(name, "empty") == 0
	|| strcmp(name, "adm") == 0)
		error(Ename);

	i = 0;
	if(flg & Lmut){
		p = packsnap(buf[0], sizeof(buf[0]), t->gen);
		k.k = buf[0];
		k.nk = p - buf[0];
		if(btlookup(&fs->snap, &k, &kv, buf[0], sizeof(buf[0])) != 0)
			panic("snap missing kvp");
		unpacktree(&c, kv.v.v, kv.v.nv);

		atomic_swap_uint(&n.memref, 1);
		n.dirty = 0;
		n.nlbl = 1;
		n.nref = 0;
		n.ht = c.ht;
		n.bp = c.bp;
		n.succ = -1;
		n.pred = -1;
		n.base = t->gen;
		n.gen = fs->nextgen++;
		n.memgen = fs->nextgen++;

		t->nref++;
		m[i].op = Oincref;
		retag2kv(t->gen, -1, 0, 1, &m[i].p, buf[i], sizeof(buf[i]));
		i++;
		m[i].op = Oinsert;
		lbl2kv(name, n.gen, flg, &m[i].p, buf[i], sizeof(buf[i]));
		i++;
		m[i].op = Oinsert;
		tree2kv(&n, &m[i].p, buf[i], sizeof(buf[i]));
		i++;
	}else{
		t->nlbl++;

		m[i].op = Orelink;
		retag2kv(t->gen, t->succ, 1, 0, &m[i].p, buf[i], sizeof(buf[i]));
		i++;

		m[i].op = Oinsert;
		lbl2kv(name, t->gen, flg, &m[i].p, buf[i], sizeof(buf[i]));
		i++;
	}
	gefs_btupsert(&fs->snap, m, i);
}

/*
 * Updates a snapshot; keeps the generation the same if possible,
 * otherwise moves to a new generation. A snapshot may only stay
 * at the same generation as long as it is at the tip of a snapshot
 * list; once it's observable by a derived snapshot it must be
 * immutable.
 */
Tree*
gefs_updatesnap(Tree *o, char *lbl, int flg)
{
	char buf[4][Keymax]; // FIXME: size
	Msg m[4];
	Tree *t;
	int i;

	if(!o->dirty)
		return o;

	tracex("updatesnap", o->bp, o->memgen, getcallerpc(&o));
	t = malloc(sizeof(Tree), M_TEMP, M_WAITOK|M_ZERO);
	atomic_swap_uint(&t->memref, 1);
	t->dirty = 0;

	t->nlbl = 1;
	t->nref = 0;
	t->ht = o->ht;
	t->bp = o->bp;
	t->succ = -1;
	t->base = o->base;
	t->gen = o->memgen;
	t->memgen = fs->nextgen++;

	i = 0;
	o->nlbl--;
	if(o->nlbl == 0 && o->nref == 0){
		t->pred = o->pred;
		if(t->pred != -1){
			m[i].op = Orelink;
			retag2kv(t->pred, t->gen, 0, 0, &m[i].p, buf[i], sizeof(buf[i]));
			i++;
		}
	}else{
		t->pred = o->gen;
		m[i].op = Orelink;
		retag2kv(t->pred, t->gen, -1, 0, &m[i].p, buf[i], sizeof(buf[i]));
		i++;
	}

	m[i].op = Oinsert;
	tree2kv(t, &m[i].p, buf[i], sizeof(buf[i]));
	i++;
	m[i].op = Oinsert;
	lbl2kv(lbl, t->gen, flg, &m[i].p, buf[i], sizeof(buf[i]));
	i++;
	gefs_btupsert(&fs->snap, m, i);

	/* only update the dirty status after we sync */
	o->dirty = 0;

	/* this was the last ref to the snap */
	if(o->nlbl == 0 && o->nref == 0)
		gefs_delsnap(o, t->gen, nil);
	gefs_limbo(DFclose, &o->limbo);
//	poperror();
	return t;
}


Tree*
opentree(vlong gen)
{
	char *p, buf[Kvmax]; // FIXME: size
	Mount *mnt;
	Tree *t;
	Kvp kv;
	Key k;

	for(mnt = agetp(&fs->mounts); mnt != nil; mnt = mnt->next){
		t = agetp(&mnt->root);
		if(t->gen == gen){
			atomic_add_int_nv(&t->memref, 1);
			return t;
		}
	}

	t = malloc(sizeof(Tree), M_TEMP, M_WAITOK|M_ZERO);
//	if(waserror()){
//		free(t);
//		nexterror();
//	}
	p = packsnap(buf, sizeof(buf), gen);
	k.k = buf;
	k.nk = p - buf;
	if(btlookup(&fs->snap, &k, &kv, buf, sizeof(buf)) != 0)
		panic("missing tree");
	unpacktree(t, kv.v.v, kv.v.nv);
	atomic_swap_uint(&t->memref, 1);
	t->memgen = fs->nextgen++;
//	poperror();
	return t;
}

/*
 * open snapshot by label, returning a tree.
 */
Tree*
gefs_opensnap(char *label, int *flg)
{
	char *p, buf[Kvmax]; // FIXME: size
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

	return opentree(gen);
}

void
gefs_closesnap(Tree *t)
{
	if(t == nil)
		return;
	if(atomic_dec_int_nv(&t->memref) != 0)
		return;
	gefs_limbo(DFtree, &t->limbo);
}

void
gefs_dlsync(void)
{
	Dlist *dl, *n;

	tracem("dlsync");
	dlflush(&fs->snapdl);
	for(dl = fs->dlhead; dl != nil; dl = n){
		n = dl->cnext;
		dlflush(dl);
	}
}

/*
 * Marks a block as killed by the tree
 * t, which means that it will be free
 * for use after t is reclaimed.
 *
 * t must be an active snapshot with
 * no successors.
 */
void
gefs_killblk(Tree *t, Bptr bp)
{
	Blk *b;
	Dlist *dl;
	char *p;

	/* 
	 * When we have a forked snap, blocks allocated before the fork
	 * are the responsibility of the other chain; in this chain, we
	 * leak it and let the last reference in the other chain clean up
	 */
	if(t == &fs->snap)
		dl = &fs->snapdl;
	else if(bp.gen > t->base)
		dl = getdl(t->memgen, bp.gen);
	else
		return;
//	if(waserror()){
//		putdl(dl);
//		nexterror();
//	}
	if(!dl->dirty || Logspc - dl->logsz < Logslop){
		b = gefs_newblk(&fs->snap, Tdlist);
		if(dl->tl.addr == -1)
			dl->tl = b->bp;
		b->logp = dl->hd;
		dl->hd = b->bp;
		dl->dirty = 1;
		dl->logsz = 0;	
//		gefs_cacheins(b);
	}else{
		b = gefs_getblk(dl->hd, 0);
	}
	
	p = b->data + dl->logsz;
	dl->logsz += 8;
	gefs_setflag(b, Bdirty, 0);
	PACK64(p, bp.addr);
//	poperror();
	/* hack: we want to cache it, so finalize and toss it in the queue */
	gefs_finalize(b);
	gefs_dropblk(b);
	putdl(dl);
}
