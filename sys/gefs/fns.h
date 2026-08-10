extern Gefs*	fs;
extern int	debug;
extern int	permissive;
extern char*	reamuser;
extern Errctx**	errctx;
extern Blk*	blkbuf;
extern int	noneid;
extern int	nogroupid;
extern int	admid;
extern int	fuzzonly;
extern ulong	fuzzseed;
extern const struct vops gefs_vops;

#define	UNPACK8(p)	(((uchar*)(p))[0])
#define	UNPACK16(p)	((((uchar*)(p))[0]<<8)|(((uchar*)(p))[1]))
#define	UNPACK32(p)	((((uchar*)(p))[0]<<24)|(((uchar*)(p))[1]<<16)|\
				(((uchar*)(p))[2]<<8)|(((uchar*)(p))[3]))
#define	UNPACK64(p)	(((u64int)(((uchar*)(p))[0])<<56)|((u64int)(((uchar*)(p))[1])<<48)|\
			((u64int)(((uchar*)(p))[2])<<40)|((u64int)(((uchar*)(p))[3])<<32)|\
			((u64int)(((uchar*)(p))[4])<<24)|((u64int)(((uchar*)(p))[5])<<16)|\
			((u64int)(((uchar*)(p))[6])<<8)|((u64int)(((uchar*)(p))[7])))

#define	PACK8(p,v)	do{(p)[0]=(v);}while(0)
#define	PACK16(p,v)	do{(p)[0]=(v)>>8;(p)[1]=(v);}while(0)
#define	PACK32(p,v)	do{(p)[0]=(v)>>24;(p)[1]=(v)>>16;(p)[2]=(v)>>8;(p)[3]=(v);}while(0)
#define	PACK64(p,v)	do{(p)[0]=(v)>>56;(p)[1]=(v)>>48;(p)[2]=(v)>>40;(p)[3]=(v)>>32;\
			   (p)[4]=(v)>>24;(p)[5]=(v)>>16;(p)[6]=(v)>>8;(p)[7]=(v);}while(0)

#define	emalloc(sz, zero)	malloc((sz), M_TEMP, M_WAITOK | ((zero) ? M_ZERO : 0))

Blk*	gefs_newdblk(Tree*, vlong, int);
Blk*	gefs_newblk(Tree*, int);
Blk*	gefs_dupblk(Tree*, Blk*);
Blk*	gefs_getroot(Tree*, int*);
Blk*	gefs_getblk(Bptr, int);
Blk*	gefs_holdblk(Blk*);
void	gefs_dropblk(Blk*);
int	gefs_rawio(Blk*, int);

#define newblk		gefs_newblk
#define newdblk		gefs_newdblk
#define dupblk		gefs_dupblk
#define getroot		gefs_getroot
#define holdblk		gefs_holdblk
#define dropblk		gefs_dropblk
#define loadarena	gefs_loadarena
#define loadlog		gefs_loadlog
#define broke		gefs_broke
#define flushlog	gefs_flushlog
#define getarena	gefs_getarena
#define compresslog	gefs_compresslog
#define logbarrier	gefs_logbarrier

void	lrutop(Blk*);
void	lrubot(Blk*);

void	qinit(Syncq*);
void	gefs_qput(Syncq*, Qent);

Arena*	getarena(vlong);
void	gefs_syncblk(Blk*);
void	gefs_enqueue(Blk*);
void	gefs_epochstart(void);
void	gefs_epochend(void);
int	gefs_epochclean(void);
void	gefs_limbo(int op, Limbo*);
void	gefs_freeblk(Tree*, Blk*);
void	gefs_freebp(Tree*, Bptr);
int	logbarrier(Arena *, vlong);
void	gefs_killblk(Tree*, Bptr);
ushort	gefs_blkfill(Blk*);
uvlong	gefs_blkhash(Blk*);
uvlong	gefs_bufhash(void*, size_t);
u32int	gefs_ihash(uvlong);
void	gefs_finalize(Blk*);
int	gefs_sync(struct mount *, int, int, struct ucred *, struct proc *);
Mount*	gefs_getmount(char*);
void	gefs_clunkmount(Mount*);
Dent*	gefs_getdent(Mount*, vlong, Xdir*);
void	gefs_clunkdent(Mount*, Dent*);
void	gefs_touch(Dent*, Msg*);
int	gefs_vget(struct mount*, ino_t, struct vnode**);

Tree*	gefs_updatesnap(Tree*, char*, int);
void	gefs_tagsnap(Tree*, char*, int);
int	gefs_delsnap(Tree*, vlong, char*);
void	gefs_freedl(Dlist*);
Tree*	opentree(vlong);
Tree*	gefs_opensnap(char*, int*);
void	gefs_closesnap(Tree*);
void	reamfs(char*);
void	growfs(char*);
int	loadarena(Arena*, Bptr);
void	loadfs(char*);
void	loadlog(Arena*, Bptr);
void	flushlog(Arena*);
int	scandead(Dlist*, int, void(*)(Bptr, void*), void*);
int	endfs(void);
void	gefs_compresslog(Arena*);
void	gefs_dlsync(void);
void	setval(Blk*, Kvp*);

Conn*	newconn(int, int, int);
void	putconn(Conn*);
int	gefs_upsert(Mount*, Msg*, int);
int	gefs_btupsert(Tree*, Msg*, int);
int	btlookup(Tree*, Key*, Kvp*, char*, int);
void	btnewscan(Scan*, char*, int);
int	btenter(Tree*, Scan*);
int	btnext(Scan*, Kvp*);
void	btexit(Scan*);

int	gefs_checkflag(Blk *b, int, int);
void	gefs_setflag(Blk *b, int, int);

char*	estrdup(char*);

int	gefs_keycmp(Key *, Key *);
void	gefs_cpkey(Key*, Key*, char*, int);
void	gefs_cpkvp(Kvp*, Kvp*, char*, int);

/* for dumping */
void	getval(Blk*, int, Kvp*);
void	getmsg(Blk*, int, Msg*);
Bptr	getptr(Kvp*, int*);

void	initshow(void);
void	gefs_dump_bptr(Bptr);
void	gefs_dump_msg(Msg*, int);
void	gefs_dump_kvp(Kvp*, int);
void	gefs_dump_key(Key*);
void	gefs_dump_arange(Arange*);
void	gefs_dump_qid(Qid);
void	gefs_dump_blk(Blk*, char*, int);
void	gefs_dump_bp(Bptr, int);
void	gefs_dump_treeroot(Tree*);
int	checkfs(int);


#define dprint(...) \
//		if(debug) printf(__VA_ARGS__)

#define fatal(...) \
	do { printf(__VA_ARGS__); panic("gefs fatal"); } while(0)

#define tracex(msg, bp, v0, v1)	do {} while(0)
#define traceb(msg, bp)		do {} while(0)
#define tracev(msg, v0)		do {} while(0)
#define tracem(msg)		do {} while(0)

#define bassert(b, cond)	assert(cond)

//label_t*	_waserror(void);
//_Noreturn void	error(char*, ...);
#define error(...)	panic("%s", __VA_ARGS__)
_Noreturn void	broke(char*, ...);
_Noreturn void	nexterror(void);
//#define waserror()	(setjmp(_waserror()))
#define errmsg()	((*errctx)->err)
//#define	poperror()	assert((*errctx)->nerrlab-- > 0)
#define estacksz()	((*errctx)->nerrlab)
void	writetrace(void*, vlong);
void	_trace(char*, Bptr, vlong, vlong);
char*	packstr(char*, char*, char*, int);

void	dir2kv(vlong, Xdir*, Kvp*, char*, int);
void	dir2statbuf(Xdir*, struct vattr*);
void	dlist2kv(Dlist*, Kvp*, char*, int);
void	lbl2kv(char*, vlong, uint, Kvp*, char*, int);
void	link2kv(vlong, vlong, Kvp*, char*, int);
char*	retag2kv(vlong, vlong, int, int, Kvp*, char*, int);
void	tree2kv(Tree*, Kvp*, char*, int);

void	kv2dir(Kvp*, Xdir*);
void	kv2dlist(Kvp*, Dlist*);
void	kv2link(Kvp*, vlong*, vlong*);
void	kv2qid(Kvp*, Qid*);
void	kv2statbuf(Kvp*, struct vattr*);
int	kv2dirent(Kvp*, char*, int);

char*	packarena(char*, int, Arena*);
char*	packbp(char*, int, Bptr*);
char*	packdkey(char*, int, vlong, char*, int);
char*	packdval(char*, int, Xdir*);
char*	packlbl(char*, int, char*);
char*	packsnap(char*, int, vlong);
char*	packsuper(char*, int, vlong);
char*	packtree(char*, int, Tree*);
char*	packsb(char*, int, Gefs*);

char*	unpackarena(Arena*, char*, int);
Bptr	unpackbp(char*, int);
char*	unpackdkey(char*, int, vlong*);
Tree*	unpacktree(Tree*, char*, int);
int	gefs_unpacksb(Gefs*, char*, int);
char*	unpackstr(char*, char*, char**);

Chan*	gefs_mkchan(int);
void*	gefs_chrecv(Chan*);
void	gefs_chsend(Chan*, void*);
void	gefs_freeamsg(Amsg*);
void	runfs(int, void*);
void	runmutate(int, void*);
void	runread(int, void*);
void	runcons(int, void*);
void	runtasks(int, void*);
void	runsync(int, void*);
int	gefs_syncfs(void);
void	gefs_sweep(void*);
void	runsnap(int, void*);

/* fuzzing and testing */
void	fzinit(void);
void	fzwrite(int, void*);
void	fzscan(int, void*);

/* debug prints */
void	gefs_rshowblk(Blk*, int, int);

/* vnops */
int	gefs_allocvp(struct mount*, struct vnode**, vlong);

/* Plan 9 compatibility */
#define lock(lk)	rw_enter_write(lk)
#define unlock(lk)	rw_exit_write(lk)
#define ASSERT_LOCKED(lk)	assert(rw_status(lk) != 0)
#define qlock(lk)	rw_enter_write(lk)
#define qunlock(lk)	rw_exit_write(lk)
#define aincl(p, v)	atomic_add_int_nv((p), (v))
#define aswapl(p, v)	atomic_swap_uint((p), (v))
#define aswapp(p, v)	atomic_swap_ptr((p), (v))
#define agetl(p)	atomic_load_int(p)
#define agetv(p)	((vlong)atomic_load_long((void*)p))
#define agetp(p)	(*(p))
#define acasp(p, o, n)	atomic_cas_ptr(p, o, n)
#define acasl(p, o, n)	atomic_cas_uint(p, o, n)
#define getcallerpc(a)	((uintptr)__builtin_return_address(0))
