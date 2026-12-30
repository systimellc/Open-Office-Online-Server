/*
 * Copyright (C) Bruli, 2026
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * vrt_farm.h - internal definitions of the farm: an OpenVMS Cluster of
 * servers that share nothing - no disks, no domain, no failover cluster
 * service - with the OpenVMS distributed lock manager on it.
 *
 * The OpenVMS Cluster is the definition, term for term:
 *   - every node has VOTES (1, or 0 for a node that does not vote); the
 *     farm has EXPECTED_VOTES, the votes of all its voting nodes. QUORUM
 *     as VMS has it: when the cluster forms, the estimate (EXPECTED_VOTES
 *     + 2) / 2, rounded down; in the running cluster, computed with every
 *     state transition, (VOTES + 2) / 2, rounded down, VOTES being the
 *     votes of all members - and never below the quorum the cluster had: a
 *     node that is lost lowers it for nobody, only a node that leaves does
 *     (VMS's REMOVE_NODE). Here the configuration holds EXPECTED_VOTES and
 *     changes only when a node joins or leaves, so the quorum it had is
 *     the estimate from EXPECTED_VOTES, and both come to one computation:
 *     (the higher of EXPECTED_VOTES and VOTES, + 2) / 2 (farm.c,
 *     quorum_of, cfg_quorum). Systime's rule on top: the number of voting
 *     nodes is odd - an even number can split into two halves of which
 *     neither has quorum, and a farm of two has no quorum without a quorum
 *     disk, which shared nothing has not;
 *   - no node is special, and no one assigns votes: the farm balances them
 *     itself with every change of its configuration (a node joins or
 *     leaves). Every node votes, except - when the farm has an even number
 *     of nodes - the one with the highest id (VOTES 0); EXPECTED_VOTES is
 *     the number of voting nodes, odd by construction. A farm of two is so
 *     one voting node and one that serves without a vote: it has no
 *     failover - the user's rule that two nodes are not a cluster. The
 *     coordinator of a transition is not configured either: it is the node
 *     with the lowest id among those that reach each other, whichever that
 *     is at the time;
 *   - a change of the configuration takes effect with a state transition,
 *     and only when the nodes that accept it have quorum under the old
 *     configuration and those that stay members have quorum under the new
 *     one: no two parts of the farm can ever have quorum at the same time,
 *     with the old configuration or the new;
 *   - a node proves it belongs to the farm with the cluster group number
 *     and the cluster password (CLUSTER_AUTHORIZE.DAT);
 *   - the connection manager keeps a virtual circuit to every other node,
 *     with hello messages. A circuit that carries nothing for TIMVCFAIL is
 *     broken; a node whose circuits are broken is removed by a cluster
 *     state transition once it has not come back within RECNXINTERVAL;
 *   - a state transition is run by one coordinator: it proposes the new
 *     membership, every node of it accepts, the coordinator commits. A
 *     transition is numbered; every node of the farm agrees on the number
 *     and on the members of each;
 *   - without quorum nothing is granted: the quorum hang, until quorum is
 *     back. A node that was removed while it was cut off, and hears of it,
 *     leaves with CLUEXIT - its process stops, as the node crashes with the
 *     bugcheck of that name;
 *   - the lock manager: the resource directory is spread over the members
 *     (a hash of the resource name); a resource is mastered on the node
 *     that took its first lock; after every transition the lock database
 *     is rebuilt: masters that are still members keep their resources and
 *     value blocks, the resources of a master that left are mastered anew
 *     on the first node that rebuilds them, the locks of departed nodes
 *     are released, and a value block that a departed node held in PW or
 *     EX is marked not valid (SS$_VALNOTVALID);
 *   - lock remastering, VMS's own balancing: a resource that another node
 *     uses much more than its master moves there (farm_lock.c), so the
 *     masters follow the work, without anyone placing them. With the
 *     directory spread over the members and the votes balanced by the
 *     farm, the farm balances itself: no node is configured to be special.
 *
 * The pieces (one source each):
 *   farm_crypto.c  SHA-256, HMAC, HKDF, ChaCha20-Poly1305: the circuits
 *   farm_net.c     the circuits: TCP, the handshake with the cluster
 *                  password, encrypted messages, the thread with the timers
 *   farm.c         the connection manager: configuration, membership,
 *                  state transitions, quorum, create and join, the API
 *   farm_lock.c    the lock manager: directory, masters, queues, value
 *                  blocks, the rebuild, and the interface $ENQ (enq.c) uses
 *
 * A node is one process (a WOPI server's service).
 *
 * Locking: one mutex per node (f->m) guards everything in vrt$$farm. The
 * routines marked "f->m held" expect it; completion and blocking ASTs are
 * never called with it held - they go through the node's dispatch thread.
 */
#ifndef VRT_FARM_H
#define VRT_FARM_H

#include "vrt_int.h"
#include "vrt_sys.h"
#include "vrt_dlm.h"

/* ---- crypto (farm_crypto.c) -------------------------------------------- */
typedef struct {
    uint32_t      h[8];
    uint64_t      len;
    unsigned char buf[64];
    unsigned int  n;
} vrt$$sha256;

void vrt$$sha256_init(vrt$$sha256 *c);
void vrt$$sha256_add(vrt$$sha256 *c, const void *p, size_t n);
void vrt$$sha256_end(vrt$$sha256 *c, unsigned char out[32]);
void vrt$$hmac_sha256(const void *k, size_t klen, const void *m, size_t mlen, unsigned char out[32]);
int  vrt$$hkdf_sha256(const void *ikm, size_t ilen, const void *salt, size_t slen, const void *info,
                      size_t nlen, unsigned char *out, size_t olen);
void vrt$$chacha20(const unsigned char key[32], uint32_t counter, const unsigned char nonce[12],
                   const unsigned char *in, unsigned char *out, size_t n);
void vrt$$poly1305(const unsigned char key[32], const unsigned char *m, size_t n, unsigned char tag[16]);
void vrt$$aead_seal(const unsigned char key[32], const unsigned char nonce[12], const unsigned char *aad,
                    size_t alen, const unsigned char *pt, unsigned char *ct, size_t n, unsigned char tag[16]);
int  vrt$$aead_open(const unsigned char key[32], const unsigned char nonce[12], const unsigned char *aad,
                    size_t alen, const unsigned char *ct, unsigned char *pt, size_t n,
                    const unsigned char tag[16]);

/* ---- sizes -------------------------------------------------------------- */
#define FARM_MAXNODE   63            /* node ids 1..63: a 64-bit set       */
#define FARM_NAMELEN   15            /* a node's name: the computer name
                                        of the server (Windows: at most 15
                                        characters), upper case as SCSNODE */
#define FARM_ADDRLEN   127           /* host:port, [v6]:port               */
#define FARM_PWDLEN    31            /* the cluster password: 1..31        */
#define FARM_RESLEN    (DLM_LOCKSPACE_LEN + 1 + DLM_RESNAME_MAXLEN)
#define FARM_LVBLEN    DLM_USER_LVB_LEN
#define FARM_KEYLEN    32
#define FARM_FRAMEMAX  65536         /* largest message on a circuit       */
#define FARM_CFGMAX    8192          /* the farm's configuration as text   */

/* ---- times (milliseconds) --------------------------------------------------
 * TIMVCFAIL and RECNXINTERVAL are the VMS parameters of the same names, in
 * the farm's configuration (VMS units: TIMVCFAIL in 1/100 s, RECNXINTERVAL
 * in s) and the same on every node. Their VMS defaults: 1600 (16 s) and 20.
 * Why they make the farm safe: a node cut off from the others sees its
 * circuits fail after TIMVCFAIL and, without the votes of the others, has
 * no quorum from then on - it grants nothing. The others remove it only
 * after TIMVCFAIL and then RECNXINTERVAL more: by then it has long stopped.
 * And a transition that removes a node whose circuits had not failed yet
 * (it was left out because it could not see every member) waits TIMVCFAIL
 * after its proposal before anything is granted: the hellos that kept the
 * removed node's quorum stopped when its members accepted the proposal. */
#define FARM_HELLO_MS    1000        /* a hello on every circuit           */
#define FARM_DIAL_MS     1000        /* between attempts to reach a node   */
#define FARM_PROPOSE_MS  3000        /* a proposal not accepted in time    */
#define FARM_TICK_MS     100         /* the timer thread's granularity     */
#define FARM_JOIN_MS     30000       /* how long a join may take           */
#define FARM_BALANCE_MS  5000        /* remastering: how often masters look */
#define FARM_REMASTER_MIN 16         /* ... at least as many requests of the
                                        other node in that time, and more
                                        than twice the master's own        */
#define FARM_TOMB_MS     60000       /* a moved resource's tombstone lives  */

typedef uint64_t farm_set;           /* bit n: node n                      */
#define FARM_BIT(n) ((farm_set) 1 << (n))

/* ---- a node's view of the others ----------------------------------------- */
typedef struct farm_link farm_link;

typedef struct {
    unsigned int id;                 /* 0: slot not used                   */
    unsigned int votes;              /* VOTES: 0 or 1                      */
    char         name[FARM_NAMELEN + 1];
    char         addr[FARM_ADDRLEN + 1];
    farm_link   *link;               /* the virtual circuit, or NULL       */
    uint64_t     last_rx;            /* last message on it (mono ms)       */
    uint64_t     next_dial;
    uint64_t     next_hello;
    uint64_t     vc_lost_at;         /* its circuit broke (0: up/never)    */
    /* from its last hello */
    farm_set     reach;              /* the nodes it has circuits to       */
    uint64_t     hello_tn;           /* its transition                     */
    farm_set     hello_members;      /* the members of that transition     */
    int          hello_confirms;     /* it is in that transition, not in
                                        the middle of the next one         */
    uint64_t     hello_at;
    unsigned int hello_cfg;          /* its configuration's version        */
    uint64_t     incarnation;        /* random per process start           */
    uint64_t     inc_at_tn;          /* its incarnation at our last commit */
} farm_node;

/* states of a node. Their numbers are the ones a program gets from
 * VRT$FARM_STATE (vrt$routines.h): named there, taken from there, so that
 * the two cannot come apart. */
enum {
    F_FORMING = VRT$K_FARM_FORMING,          /* not a member yet           */
    F_TRANSITION = VRT$K_FARM_TRANSITION,    /* accepted a proposal        */
    F_REBUILD = VRT$K_FARM_REBUILD,          /* member; lock database
                                                rebuilding                 */
    F_RUNNING = VRT$K_FARM_MEMBER,           /* member with quorum         */
    F_HUNG = VRT$K_FARM_QUORUM_LOST,         /* member without quorum: the
                                                quorum hang                */
    F_STOPPED = VRT$K_FARM_STOPPED
};

/* ---- the lock database (farm_lock.c) ---------------------------------- */
enum {                               /* this node's locks                  */
    O_LOOKUP = 1,                    /* asking the directory for the master */
    O_WAIT,                          /* new lock, at its master            */
    O_GRANTED,
    O_CONVERT,                       /* conversion, at its master          */
    O_RELEASED                       /* released with a value block written
                                        (or marked not valid): kept until
                                        the master confirms it (M_RELEASED)
                                        or a rebuild has delivered it      */
};
enum { Q_GRANT = 1, Q_CONVERT, Q_WAIT }; /* queues at the master           */

typedef struct farm_olk {
    struct farm_olk *hnext;
    uint32_t         lkid;
    int              state;          /* O_*                                */
    int              gr, rq;         /* granted (-1 none), requested       */
    uint32_t         flags;          /* DLM_LKF_* of the pending request   */
    unsigned int     master;         /* its resource's master (0: unknown) */
    int              sent;           /* the pending request is at the master */
    uint64_t         rebuilt_tn;     /* sent in the rebuild of transition  */
    int              rb_wait;        /* rebuild: its master is being asked */
    int              cancel;         /* a cancel waits for the master      */
    void            *cancel_arg;
    struct dlm_lksb *lksb;
    void           (*ast)(void *);
    void           (*bast)(void *);
    void            *arg;
    int              have_lvb;       /* lvb holds the value block          */
    unsigned char    lvb[FARM_LVBLEN];
    uint64_t         lvbseq;
    unsigned int     nlen;
    unsigned char    name[FARM_RESLEN];
} farm_olk;

typedef struct farm_mlk {            /* a lock at its resource's master    */
    struct farm_mlk *next;
    unsigned int     node;
    uint32_t         lkid;
    int              gr, rq, q;
    uint64_t         seq;            /* order of arrival in its queue      */
    int              valblk;
    int              noqueue;
    int              bast_sent;
    int              have_lvb;       /* rebuild: the holder's copy         */
    unsigned char    lvb[FARM_LVBLEN];
    uint64_t         lvbseq;
} farm_mlk;

typedef struct farm_res {            /* a resource mastered on this node   */
    struct farm_res *hnext;
    unsigned int     nlen;
    unsigned char    name[FARM_RESLEN];
    unsigned char    lvb[FARM_LVBLEN];
    uint64_t         lvbseq;         /* +1 with every write                */
    int              lvb_invalid;
    int              kept;           /* rebuild: mastered here before      */
    int              lvb_known;      /* rebuild: a release brought its value */
    farm_mlk        *locks;
    /* remastering */
    unsigned int     moving;         /* handed to this node, not confirmed:
                                        requests for it are held          */
    unsigned int     moved_to;       /* a tombstone: it went to this node  */
    uint64_t         moved_at;
    struct farm_defer *held_h, *held_t;
    uint16_t         act[FARM_MAXNODE + 1];  /* requests per node, decaying */
} farm_res;

typedef struct farm_dir {            /* a directory entry on this node     */
    struct farm_dir *hnext;
    unsigned int     master;
    uint64_t         seq;            /* rebuild: the master's value block
                                        version (M_DIRREG)                 */
    unsigned int     nlen;
    unsigned char    name[FARM_RESLEN];
} farm_dir;

/* an AST, a configuration to save, or a change of state, on its way to
 * the dispatch thread */
typedef struct farm_ev {
    struct farm_ev  *next;
    int              kind;           /* EV_AST, EV_SAVE, EV_MSG, EV_WATCH  */
    void           (*fn)(void *);
    void            *arg;
    struct dlm_lksb *lksb;           /* NULL: a blocking AST               */
    int              status;
    int              sbflags;
    uint32_t         lkid;
    int              lvb;            /* copy val into lksb->sb_lvbptr      */
    unsigned char    val[FARM_LVBLEN];
    char            *text;           /* EV_SAVE, EV_MSG: the text          */
    size_t           tlen;
} farm_ev;

enum { EV_AST = 0, EV_SAVE, EV_MSG, EV_WATCH };

/* a message the lock manager could not act on yet (a rebuild, the hang) */
typedef struct farm_defer {
    struct farm_defer *next;
    unsigned int       from;
    size_t             len;
    unsigned char      msg[1];
} farm_defer;

#define FARM_HASH 1024

/* ---- a node ----------------------------------------------------------- */
typedef struct vrt$$farm {
    vrt$$mutex     m;
    vrt$$cond      cv;
    unsigned int   zone;
    unsigned int   self;             /* this node's id                     */
    int            networked;        /* 0: a node of its own, no circuits  */
    int            state;            /* F_*                                */
    farm_node      node[FARM_MAXNODE + 1];
    /* the configuration, the same on every node (cfg_version) */
    unsigned int   cfg_version;
    unsigned int   group;            /* cluster group number, 1..4095      */
    unsigned int   expected_votes;   /* EXPECTED_VOTES: odd                */
    unsigned int   recnxinterval;    /* RECNXINTERVAL, seconds             */
    unsigned int   timvcfail;        /* TIMVCFAIL, 1/100 s                 */
    unsigned char  key[FARM_KEYLEN]; /* from group number and password    */
    vrt$farm_rtn   save;             /* the program keeps the configuration */
    vrt$farm_rtn   msg;              /* the console: %CNXMAN messages      */
    vms_arg_t      prm;
    vrt$ast_rtn    watch;            /* AST at every change of state       */
    vms_arg_t      watch_prm;
    void         (*cluexit)(struct vrt$$farm *f);   /* tests: instead of
                                        stopping the process               */
    uint64_t       incarnation;      /* random per process start           */
    /* membership: the last committed transition */
    uint64_t       tn;
    farm_set       members;
    uint64_t       accepted;         /* the highest transition accepted    */
    farm_set       acc_members;      /* the nodes that accept it           */
    farm_set       acc_keep;         /* its members: the nodes that accept
                                        it and are in its configuration    */
    char          *acc_cfg;          /* its configuration, if it changes   */
    size_t         acc_cfg_len;
    unsigned int   acc_cfg_version;
    uint64_t       accepted_at;
    int            dirty;            /* a member's circuit broke since the
                                        last commit                        */
    farm_set       departed;         /* left or restarted at the commit    */
    uint64_t       hold_until;       /* nothing granted before (see times) */
    /* as coordinator */
    uint64_t       c_tn;
    farm_set       c_members, c_acks;  /* the nodes that must accept, did   */
    farm_set       c_keep;           /* the members after the commit       */
    int            c_with_cfg;       /* the proposal carries c_cfg         */
    uint64_t       c_cfg_until;      /* c_cfg given up then                */
    uint64_t       c_deadline;
    char          *c_cfg;            /* a configuration change waiting     */
    size_t         c_cfg_len;
    unsigned int   c_cfg_version;
    /* joins this node answers (circuits of nodes not in the farm yet) */
    void          *joins;
    /* lock database */
    farm_olk      *olk[FARM_HASH];
    uint32_t       next_lkid;
    farm_res      *res[FARM_HASH];
    farm_dir      *dir[FARM_HASH];
    uint64_t       seq;
    farm_set       dirdone;          /* rebuild: directory part done       */
    farm_set       rebuilt;          /* rebuild: lock part done            */
    int            locks_sent;       /* rebuild: this node's locks are out */
    farm_defer    *defer_h, *defer_t;
    farm_defer    *self_h, *self_t;  /* this node's messages to itself    */
    int            self_busy;        /* ... being worked                   */
    unsigned int   rb_pending;       /* rebuild: lookups not answered yet  */
    uint64_t       next_balance;     /* remastering: the next look         */
    /* dispatch thread */
    farm_ev       *ev_h, *ev_t;
    vrt$$cond      ev_cv;
    int            ev_started;
    int            ev_stop;
    int            ev_running;
    /* circuits (farm_net.c) */
    void          *net;
    /* tests: circuits to these nodes are cut (a partition) */
    farm_set       cut;
} vrt$$farm;

/* ---- farm.c ------------------------------------------------------------ */
unsigned int vrt$$farm_quorum(const vrt$$farm *f);
farm_set     vrt$$farm_voters(const vrt$$farm *f);
unsigned int vrt$$farm_votes(const vrt$$farm *f, farm_set s);
unsigned int vrt$$farm_dirnode(const vrt$$farm *f, const unsigned char *name, unsigned int nlen);
uint64_t     vrt$$farm_timvcfail_ms(const vrt$$farm *f);
uint64_t     vrt$$farm_recnx_ms(const vrt$$farm *f);
void         vrt$$farm_tick(vrt$$farm *f, uint64_t now);            /* f->m held */
void         vrt$$farm_recv(vrt$$farm *f, unsigned int from, const unsigned char *msg, size_t len);
void         vrt$$farm_vc_up(vrt$$farm *f, unsigned int id, uint64_t incarnation);  /* f->m held */
void         vrt$$farm_vc_down(vrt$$farm *f, unsigned int id);       /* f->m held */
void         vrt$$farm_set_state(vrt$$farm *f, int state);           /* f->m held */
void         vrt$$farm_commit_local(vrt$$farm *f);                   /* f->m held */
size_t       vrt$$farm_cfg_text(const vrt$$farm *f, char *out, size_t cap);
unsigned int vrt$$farm_new(vrt$$farm **out);
void         vrt$$farm_free(vrt$$farm *f);
vrt$$farm   *vrt$$farm_default(void);
unsigned int vrt$$farm_run(vrt$$farm *f, const char *self_name, const char *cfg, size_t cfglen,
                           const char *password);
void         vrt$$farm_stop_node(vrt$$farm *f, int abrupt);
void         vrt$$farm_join_msg(vrt$$farm *f, void *jl, const unsigned char *msg, size_t len); /* f->m held */
void         vrt$$farm_join_gone(vrt$$farm *f, void *jl);            /* f->m held */
void         vrt$$farm_key(unsigned int group, const char *password, size_t plen, unsigned char key[FARM_KEYLEN]);

/* message types: the first byte of every message on a circuit */
enum {
    M_HELLO = 1,       /* connection manager: transition, members, circuits */
    M_PROPOSE,         /* coordinator: a new transition                     */
    M_ACCEPT,
    M_NAK,
    M_COMMIT,
    M_JOIN,            /* a node asks to be added to the farm               */
    M_JOINED,          /* the answer                                        */
    M_CFG,             /* configuration: ask for it, push it, add a node,
                          remove a node                                     */
    M_LEAVE,           /* a program asks the farm to remove a node          */
    M_SHOW,            /* a program asks a node for its view of the farm    */
    M_DIRLOOKUP = 32,  /* owner -> directory node: who masters the resource */
    M_DIRANSWER,       /* directory node -> owner: the master               */
    M_DIRREMOVE,       /* master -> directory node: resource gone           */
    M_DIRREG,          /* rebuild: master -> directory node: still mine     */
    M_DIRDONE,         /* rebuild: all of this node's DIRREG are out        */
    M_REQ,             /* owner -> master: new lock, conversion             */
    M_UNLOCK,          /* owner -> master: release, cancel                  */
    M_GRANT,           /* master -> owner: granted, refused, cancelled      */
    M_BAST,            /* master -> owner: blocking a request               */
    M_NOTMASTER,       /* master -> owner: not (any longer) the master      */
    M_REBUILD,         /* rebuild: owner -> master: a lock of the owner      */
    M_REBUILT,         /* rebuild: all of this node's locks are out          */
    M_RELEASED,        /* master -> owner: a release that wrote the value
                          block arrived                                     */
    M_RMASTER,         /* remastering: old master -> new: the resource      */
    M_RMASTERED,       /* new master -> old: taken                          */
    M_NEWMASTER,       /* new master -> owners: the resource is mine now    */
    M_DIRMOVE,         /* new master -> directory node: likewise            */
    M_FWD              /* old master -> new: a release that came too late   */
};

/* ---- farm_net.c --------------------------------------------------------- */
unsigned int vrt$$net_start(vrt$$farm *f, const char *listen_addr);
void         vrt$$net_stop(vrt$$farm *f, int abrupt);
int          vrt$$net_send(vrt$$farm *f, unsigned int to, const unsigned char *msg, size_t len); /* f->m held */
int          vrt$$net_join_reply(vrt$$farm *f, void *jl, const unsigned char *msg, size_t len); /* f->m held */
void         vrt$$net_wake(vrt$$farm *f);
void         vrt$$net_drop(vrt$$farm *f, unsigned int id);           /* f->m held */
void         vrt$$net_retire(vrt$$farm *f, unsigned int id);         /* f->m held */
unsigned int vrt$$net_join(const char *member, const char *self_name, unsigned int group,
                           const unsigned char key[FARM_KEYLEN], const unsigned char *msg, size_t len,
                           unsigned char *reply, size_t cap, size_t *rlen);

/* ---- farm_lock.c --------------------------------------------------------- */
void vrt$$lock_recv(vrt$$farm *f, unsigned int from, const unsigned char *msg, size_t len); /* f->m held */
void vrt$$lock_commit(vrt$$farm *f, farm_set old_members);   /* f->m held: start the rebuild */
void vrt$$lock_tick(vrt$$farm *f, uint64_t now);             /* f->m held */
void vrt$$lock_resume(vrt$$farm *f);                         /* f->m held: quorum back */
void vrt$$lock_balance(vrt$$farm *f, uint64_t now);          /* f->m held: remastering */
void vrt$$lock_drop_all(vrt$$farm *f);                       /* f->m held: node freed */
unsigned int vrt$$lock_start_dispatch(vrt$$farm *f);
void vrt$$lock_stop_dispatch(vrt$$farm *f);
void vrt$$lock_post_text(vrt$$farm *f, int kind, const char *text, size_t len); /* f->m held */
void vrt$$lock_post_watch(vrt$$farm *f);                               /* f->m held */
int  vrt$$farm_lock(vrt$$farm *f, uint32_t mode, struct dlm_lksb *lksb, uint32_t flags, const void *name,
                    unsigned int namelen, void (*ast)(void *), void *arg, void (*bast)(void *));
int  vrt$$farm_unlock(vrt$$farm *f, uint32_t lkid, uint32_t flags, struct dlm_lksb *lksb, void *arg,
                      int async);
int  vrt$$farm_resource_count(vrt$$farm *f);

/* ---- numbers on a circuit: little-endian, byte by byte ---------------- */
typedef struct {
    unsigned char *p;
    size_t         n, cap;
    int            bad;                /* did not fit / ran past the end    */
} farm_buf;

void         vrt$$fb_u8(farm_buf *b, unsigned int v);
void         vrt$$fb_u32(farm_buf *b, uint32_t v);
void         vrt$$fb_u64(farm_buf *b, uint64_t v);
void         vrt$$fb_bytes(farm_buf *b, const void *p, size_t n);
void         vrt$$fb_str(farm_buf *b, const void *p, size_t n);     /* u16 length + bytes */
unsigned int vrt$$fg_u8(farm_buf *b);
uint32_t     vrt$$fg_u32(farm_buf *b);
uint64_t     vrt$$fg_u64(farm_buf *b);
void         vrt$$fg_bytes(farm_buf *b, void *p, size_t n);
size_t       vrt$$fg_str(farm_buf *b, void *p, size_t cap);         /* its length */

#endif
