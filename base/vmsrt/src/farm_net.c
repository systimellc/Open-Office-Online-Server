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
 * farm_net.c - the virtual circuits of the farm (vrt_farm.h): one TCP
 * connection between every two nodes, authenticated with the cluster
 * group number and password, every message encrypted; and the thread
 * that runs them and the connection manager's clock.
 *
 * The handshake. The node with the lower id connects to the one with the
 * higher id (a node that joins connects to the member it was given). Each
 * side sends, in clear, a hello: "VFRM", version 1, the cluster group
 * number, its id and the id it expects at the other end (0: a node that
 * joins), its name, its incarnation and 32 random bytes. Both derive the
 * circuit's keys from the farm key (vrt$$farm_key: group number and
 * password) with HKDF, salted with the SHA-256 of both hellos - so every
 * circuit has keys of its own, and a hello changed on the way gives
 * different keys. Then each side sends its first encrypted message, "AUTH"
 * and that hash: whoever does not know the password cannot make one that
 * opens, and the circuit is up only when the other side's has opened.
 * A wrong group number or a name that does not match the configuration
 * ends the connection before anything is derived.
 *
 * A message on a circuit: its length (4 bytes, little-endian, at most
 * FARM_FRAMEMAX + 16), then ChaCha20-Poly1305 of it with the circuit's key
 * for that direction, the nonce a counter that starts at 0 and never
 * repeats on the circuit, the length as associated data. One that does
 * not open ends the circuit.
 *
 * The thread. One per node: the clock of the connection manager (every
 * FARM_TICK_MS), dialing the nodes it should reach, accepting, reading,
 * writing - sockets in non-blocking mode under poll(). Other threads
 * only queue messages (vrt$$net_send) and wake it through a loopback UDP
 * socket: only this thread opens, reads, writes and frees circuits.
 */
#include "vrt_farm.h"
#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
typedef SOCKET    sock_t;
typedef WSAPOLLFD pfd_t;
#  define BADSOCK      INVALID_SOCKET
#  define E_AGAIN      WSAEWOULDBLOCK
#  define E_INPROGRESS WSAEWOULDBLOCK
#  define SEND_FLAGS   0
#else
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <netdb.h>
#  include <poll.h>
#  include <fcntl.h>
#  include <unistd.h>
#  include <errno.h>
typedef int           sock_t;
typedef struct pollfd pfd_t;
#  define BADSOCK      (-1)
#  define E_AGAIN      EAGAIN
#  define E_INPROGRESS EINPROGRESS
#  define SEND_FLAGS   MSG_NOSIGNAL
#endif

enum {
    L_CONNECTING = 1,                /* non-blocking connect under way     */
    L_HELLO,                         /* waiting for the other's hello      */
    L_AUTH,                          /* waiting for the other's AUTH       */
    L_UP,
    L_CLOSING,                       /* close once the queue is out        */
    L_DEAD
};

#define HELLO_TIMEOUT_MS 10000       /* a handshake that takes longer     */
#define OUT_MAX          (64u << 20) /* a node that reads nothing: cut    */

typedef struct obuf {
    struct obuf  *next;
    size_t        n, off, size;
    unsigned char d[1];
} obuf;

struct farm_link {
    struct farm_link *next;
    sock_t            s;
    int               state;
    int               dialer;        /* this side connected                */
    unsigned int      peer;          /* node id; 0: a node that joins      */
    uint64_t          started;
    uint64_t          peer_inc;
    int               was_up;        /* it was up once                     */
    int               told;          /* its end was reported (link_kill)   */
    unsigned char     my_hello[128];
    size_t            my_hello_len;
    unsigned char     transcript[32];
    unsigned char     ktx[32], krx[32];
    uint64_t          ctx, crx;      /* message counters (nonces)          */
    unsigned char    *in;            /* bytes read, not yet a message      */
    size_t            in_n, in_cap;
    obuf             *oh, *ot;
    size_t            out_bytes;
};

typedef struct {
    sock_t        listen;
    sock_t        wake;              /* loopback UDP: wakes the thread     */
    farm_link    *links;
    int           stop;
    int           abrupt;
    int           running;
} farm_net;

/* ---- sockets on both systems ---------------------------------------------- */

/*
* Function: sock_err
*
* Description: The error of the last socket call of this thread.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sock_err(void)
{
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

/*
* Function: sock_close
*
* Description: Closes socket s.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          sock_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void sock_close(sock_t s)
{
    if (s == BADSOCK) return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

/*
* Function: sock_nonblock
*
* Description: Puts socket s into non-blocking mode, and - for TCP - without
*              the Nagle delay: a lock message is small and waited for.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          sock_t    -               IN
*       tcp        int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int sock_nonblock(sock_t s, int tcp)
{
    int one = 1;
#ifdef _WIN32
    u_long nb = 1;
    if (ioctlsocket(s, FIONBIO, &nb) != 0) return 0;
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl < 0 || fcntl(s, F_SETFL, fl | O_NONBLOCK) != 0) return 0;
    (void) fcntl(s, F_SETFD, FD_CLOEXEC);
#endif
    if (tcp) (void) setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *) &one, sizeof one);
    return 1;
}

/*
* Function: do_poll
*
* Description: poll() / WSAPoll() over n sockets, at most ms milliseconds.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       p          pfd_t *   -               IN/OUT
*       n          size_t    -               IN
*       ms         int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int do_poll(pfd_t *p, size_t n, int ms)
{
#ifdef _WIN32
    return WSAPoll(p, (ULONG) n, ms);
#else
    return poll(p, (nfds_t) n, ms);
#endif
}

/*
* Function: net_init_once
*
* Description: Windows: WSAStartup, once per process (the sockets of every
*              node). Nothing on POSIX.
*
* Parameters:
*
*       None
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void net_init_once(void)
{
#ifdef _WIN32
    WSADATA w;
    (void) WSAStartup(MAKEWORD(2, 2), &w);
#endif
}

static vrt$$once_t g_net_once = VRT$ONCE_INIT;

/*
* Function: split_addr
*
* Description: Splits "host:port" or "[v6]:port" (NUL-terminated) into host and
*              port, NUL-terminated. 1 if it is one.
*
* Parameters:
*
*       Parameter  Datatype                const/volatile  Input/Output/Both
*       a          char *                  const           IN
*       host       char[FARM_ADDRLEN + 1]  -               IN/OUT
*       port       char[8]                 -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int split_addr(const char *a, char host[FARM_ADDRLEN + 1], char port[8])
{
    size_t n = vrt$$strlen(a), colon = 0, i, h0 = 0, hn;
    for (i = 0; i < n; i++)
        if (a[i] == ':') colon = i;
    if (!colon || n - colon - 1 == 0 || n - colon - 1 > 5) return 0;
    hn = colon;
    if (a[0] == '[') {
        if (colon < 2 || a[colon - 1] != ']') return 0;
        h0 = 1;
        hn = colon - 2;
    }
    if (hn == 0 || hn > FARM_ADDRLEN) return 0;
    vrt$$move(host, a + h0, hn);
    host[hn] = 0;
    vrt$$move(port, a + colon + 1, n - colon - 1);
    port[n - colon - 1] = 0;
    return 1;
}

/*
* Function: dial
*
* Description: Starts a non-blocking TCP connection to addr (host:port):
*              resolved with getaddrinfo, the first address that takes the
*              connect. BADSOCK if none does.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       addr       char *    const           IN
*
* Side effects: Sends on the network (connect).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static sock_t dial(const char *addr)
{
    char host[FARM_ADDRLEN + 1], port[8];
    struct addrinfo hints, *res = NULL, *ai;
    sock_t s = BADSOCK;
    if (!split_addr(addr, host, port)) return BADSOCK;
    vrt$$fill(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0) return BADSOCK;
    for (ai = res; ai; ai = ai->ai_next) {
        int e;
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == BADSOCK) continue;
        if (!sock_nonblock(s, 1)) {
            sock_close(s);
            s = BADSOCK;
            continue;
        }
        if (connect(s, ai->ai_addr, (int) ai->ai_addrlen) == 0) break;
        e = sock_err();
        if (e == E_INPROGRESS || e == E_AGAIN) break;
        sock_close(s);
        s = BADSOCK;
    }
    freeaddrinfo(res);
    return s;
}

/*
* Function: listen_on
*
* Description: A listening TCP socket on the address of this node (host:port),
*              resolved the same way: the farm listens on the address the
*              others have for it, not on every interface. Windows: the address
*              exclusively (SO_EXCLUSIVEADDRUSE), so that no other program can
*              bind it over the farm; POSIX: SO_REUSEADDR for a quick restart.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       addr       char *    const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static sock_t listen_on(const char *addr)
{
    char host[FARM_ADDRLEN + 1], port[8];
    struct addrinfo hints, *res = NULL, *ai;
    sock_t s = BADSOCK;
    int one = 1;
    if (!split_addr(addr, host, port)) return BADSOCK;
    vrt$$fill(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    if (getaddrinfo(host, port, &hints, &res) != 0) return BADSOCK;
    for (ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == BADSOCK) continue;
#ifdef _WIN32
        (void) setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *) &one, sizeof one);
#else
        (void) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
        if (bind(s, ai->ai_addr, (int) ai->ai_addrlen) == 0 && listen(s, 16) == 0 && sock_nonblock(s, 0)) break;
        sock_close(s);
        s = BADSOCK;
    }
    freeaddrinfo(res);
    return s;
}

/*
* Function: wake_socket
*
* Description: The loopback UDP socket that wakes the thread: bound to
*              127.0.0.1 on a port the system picks and connected to itself,
*              non-blocking. The same on both systems (Windows has no pipe a
*              poll can wait on).
*
* Parameters:
*
*       None
*
* Side effects: Sends on the network (connect).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*   2026-12-11  Bruli       Claude       The loopback address written as its bytes; htonl is not called any more
*
* Copyright: (C) Bruli, 2026
*
*/
static sock_t wake_socket(void)
{
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == BADSOCK) return BADSOCK;
    vrt$$fill(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    /* 127.0.0.1 in network byte order, written as the four bytes it is (the
     * two in the middle are 0 from the fill above): a byte order is
     * arithmetic, and no reason for a call into the socket library */
    ((unsigned char *) &a.sin_addr)[0] = 127;
    ((unsigned char *) &a.sin_addr)[3] = 1;
    a.sin_port = 0;
    if (bind(s, (struct sockaddr *) &a, sizeof a) != 0 || getsockname(s, (struct sockaddr *) &a, &al) != 0 ||
        connect(s, (struct sockaddr *) &a, sizeof a) != 0 || !sock_nonblock(s, 0)) {
        sock_close(s);
        return BADSOCK;
    }
    return s;
}

/* ---- messages on a circuit --------------------------------------------- */

/*
* Function: queue_raw
*
* Description: Appends n bytes to the link's output queue (f->m held). 0 if
*              there is no memory or the node at the other end reads nothing
*              any more (OUT_MAX): the circuit is then closed.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       l          farm_link *      -               IN/OUT
*       p          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: Through vrt$$zalloc: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int queue_raw(vrt$$farm *f, farm_link *l, const unsigned char *p, size_t n)
{
    size_t size = sizeof(obuf) + n;
    obuf *b;
    if (l->out_bytes + n > OUT_MAX) {
        l->state = L_DEAD;
        return 0;
    }
    b = (obuf *) vrt$$zalloc(f->zone, size);
    if (!b) {
        l->state = L_DEAD;
        return 0;
    }
    b->size = size;
    b->n = n;
    vrt$$move(b->d, p, n);
    if (l->ot) l->ot->next = b;
    else l->oh = b;
    l->ot = b;
    l->out_bytes += n;
    return 1;
}

/*
* Function: nonce_of
*
* Description: The 12-byte nonce of message number c on a circuit: 4 zero
*              bytes, then c little-endian.
*
* Parameters:
*
*       Parameter  Datatype           const/volatile  Input/Output/Both
*       c          uint64_t           -               IN
*       nonce      unsigned char[12]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void nonce_of(uint64_t c, unsigned char nonce[12])
{
    int i;
    for (i = 0; i < 4; i++) nonce[i] = 0;
    for (i = 0; i < 8; i++) nonce[4 + i] = (unsigned char) (c >> (8 * i));
}

/*
* Function: queue_sealed
*
* Description: Encrypts message m (n bytes) for the circuit l and queues it
*              (f->m held): length, ciphertext, tag. 0 if it cannot be sent.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       l          farm_link *      -               IN/OUT
*       m          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: Through queue_raw, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int queue_sealed(vrt$$farm *f, farm_link *l, const unsigned char *m, size_t n)
{
    size_t total = 4 + n + 16;
    unsigned char *fr, nonce[12];
    uint32_t len = (uint32_t) (n + 16);
    int ok;
    if (n > FARM_FRAMEMAX) return 0;
    fr = (unsigned char *) vrt$$zalloc(f->zone, total);
    if (!fr) return 0;
    fr[0] = (unsigned char) len;
    fr[1] = (unsigned char) (len >> 8);
    fr[2] = (unsigned char) (len >> 16);
    fr[3] = (unsigned char) (len >> 24);
    nonce_of(l->ctx++, nonce);
    vrt$$aead_seal(l->ktx, nonce, fr, 4, m, fr + 4, n, fr + 4 + n);
    ok = queue_raw(f, l, fr, total);
    vrt$$zfree(f->zone, fr, total);
    return ok;
}

/*
* Function: link_of
*
* Description: The circuit to node id that is up, or NULL.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   const           IN
*       id         unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_link *link_of(const vrt$$farm *f, unsigned int id)
{
    farm_link *l = f->node[id].link;
    return l && l->state == L_UP ? l : NULL;
}

/*
* Function: vrt$$net_wake
*
* Description: Wakes the circuits' thread of f (a message to send).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Sends on the network (send).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$net_wake(vrt$$farm *f)
{
    farm_net *n = (farm_net *) f->net;
    char c = 1;
    if (n && n->wake != BADSOCK) (void) send(n->wake, &c, 1, 0);
}

/*
* Function: vrt$$net_send
*
* Description: Queues the message msg (len bytes) for node to (f->m held) and
*              wakes the thread. 0 if there is no circuit to it.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       to         unsigned int     -               IN
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through queue_sealed, vrt$$net_wake: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$net_send(vrt$$farm *f, unsigned int to, const unsigned char *msg, size_t len)
{
    farm_link *l;
    if (!f->net || to == 0 || to > FARM_MAXNODE || (f->cut & FARM_BIT(to))) return 0;
    l = link_of(f, to);
    if (!l || !queue_sealed(f, l, msg, len)) return 0;
    vrt$$net_wake(f);
    return 1;
}

/*
* Function: vrt$$net_join_reply
*
* Description: Queues the answer to a joining node on its circuit jl (f->m
*              held); the circuit closes once it is out.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       jl         void *           -               IN/OUT
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through queue_sealed, vrt$$net_wake: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
int vrt$$net_join_reply(vrt$$farm *f, void *jl, const unsigned char *msg, size_t len)
{
    farm_net *n = (farm_net *) f->net;
    farm_link *l;
    if (!n) return 0;
    for (l = n->links; l; l = l->next)
        if (l == (farm_link *) jl) break;
    if (!l || l->state != L_UP || l->peer != 0) return 0;
    if (!queue_sealed(f, l, msg, len)) return 0;
    l->state = L_CLOSING;
    vrt$$net_wake(f);
    return 1;
}

/*
* Function: link_kill
*
* Description: Marks circuit l dead (f->m held): the thread closes and frees it
*              at the end of its round. A member's circuit that was up: the
*              connection manager hears of it (vrt$$farm_vc_down); a joining
*              node's: its request is dropped.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       l          farm_link *  -               OUT
*
* Side effects: Through vrt$$farm_join_gone, vrt$$farm_vc_down: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void link_kill(vrt$$farm *f, farm_link *l)
{
    l->state = L_DEAD;
    if (l->told) return;
    l->told = 1;
    if (l->peer && f->node[l->peer].link == l) {
        f->node[l->peer].link = NULL;
        if (l->was_up) vrt$$farm_vc_down(f, l->peer);
    } else if (!l->peer && l->was_up) {
        vrt$$farm_join_gone(f, l);
    }
}

/*
* Function: vrt$$net_drop
*
* Description: Closes the circuit to node id (f->m held): TIMVCFAIL ran out, or
*              the configuration no longer has the node.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       id         unsigned int  -               IN
*
* Side effects: Through link_kill: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$net_drop(vrt$$farm *f, unsigned int id)
{
    farm_net *n = (farm_net *) f->net;
    farm_link *l;
    if (!n || !id || id > FARM_MAXNODE) return;
    for (l = n->links; l; l = l->next)
        if (l->peer == id && l->state != L_DEAD) link_kill(f, l);
    f->node[id].link = NULL;
}

/*
* Function: vrt$$net_retire
*
* Description: The configuration no longer has node id (f->m held): its circuit
*              is taken from the node and closed once what is queued on it is
*              out - the commit that removed the node, which it must hear to
*              leave in order. The connection manager is not told: the node is
*              gone from the configuration, not lost.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       id         unsigned int  -               IN
*
* Side effects: Through vrt$$net_wake: sends on the network.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$net_retire(vrt$$farm *f, unsigned int id)
{
    farm_net *n = (farm_net *) f->net;
    farm_link *l;
    if (!n || !id || id > FARM_MAXNODE) return;
    for (l = n->links; l; l = l->next)
        if (l->peer == id && l->state != L_DEAD) {
            l->told = 1;
            l->peer = 0;
            l->state = l->oh ? L_CLOSING : L_DEAD;
            l->started = vrt$$mono_ms();
        }
    f->node[id].link = NULL;
    vrt$$net_wake(f);
}

/* ---- the handshake -------------------------------------------------------- */

/*
* Function: make_hello
*
* Description: This side's hello into l->my_hello: "VFRM", version 1, the
*              cluster group number, its id and the id it expects at the other
*              end, its name, its incarnation, 32 random bytes. 0 if no random
*              bytes could be had.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       l          farm_link *   -               IN/OUT
*       group      unsigned int  -               IN
*       from       unsigned int  -               IN
*       to         unsigned int  -               IN
*       name       char *        const           IN
*       inc        uint64_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int make_hello(farm_link *l, unsigned int group, unsigned int from, unsigned int to, const char *name,
                      uint64_t inc)
{
    unsigned char rnd[32];
    farm_buf b = { l->my_hello, 0, sizeof l->my_hello, 0 };
    if (!vrt$$random(rnd, sizeof rnd)) return 0;
    vrt$$fb_bytes(&b, "VFRM", 4);
    vrt$$fb_u8(&b, 1);
    vrt$$fb_u8(&b, group & 0xFFu);
    vrt$$fb_u8(&b, group >> 8);
    vrt$$fb_u8(&b, from);
    vrt$$fb_u8(&b, to);
    vrt$$fb_str(&b, name, vrt$$strlen(name));
    vrt$$fb_u64(&b, inc);
    vrt$$fb_bytes(&b, rnd, sizeof rnd);
    l->my_hello_len = b.n;
    return !b.bad;
}

/*
* Function: plain_frame
*
* Description: A message in clear for the handshake: its length (4 bytes), then
*              p (n bytes), into out; the length of the whole.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*       n          size_t           -               IN
*       out        unsigned char *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t plain_frame(const unsigned char *p, size_t n, unsigned char *out)
{
    out[0] = (unsigned char) n;
    out[1] = (unsigned char) (n >> 8);
    out[2] = (unsigned char) (n >> 16);
    out[3] = (unsigned char) (n >> 24);
    vrt$$move(out + 4, p, n);
    return n + 4;
}

/*
* Function: derive_keys
*
* Description: The keys of circuit l from the farm key and both hellos: the
*              SHA-256 of the dialer's hello and the other's is the salt of
*              HKDF; the first 32 bytes are the key from the dialer, the next
*              32 the key to it.
*
* Parameters:
*
*       Parameter  Datatype                    const/volatile  Input/Output/Both
*       l          farm_link *                 -               OUT
*       key        unsigned char[FARM_KEYLEN]  const           IN
*       dh         unsigned char *             const           IN
*       dn         size_t                      -               IN
*       ah         unsigned char *             const           IN
*       an         size_t                      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void derive_keys(farm_link *l, const unsigned char key[FARM_KEYLEN], const unsigned char *dh, size_t dn,
                        const unsigned char *ah, size_t an)
{
    static const char info[] = "VMSRT farm circuit";
    unsigned char okm[64];
    vrt$$sha256 c;
    vrt$$sha256_init(&c);
    vrt$$sha256_add(&c, dh, dn);
    vrt$$sha256_add(&c, ah, an);
    vrt$$sha256_end(&c, l->transcript);
    vrt$$hkdf_sha256(key, FARM_KEYLEN, l->transcript, 32, info, sizeof info - 1, okm, sizeof okm);
    vrt$$move(l->dialer ? l->ktx : l->krx, okm, 32);
    vrt$$move(l->dialer ? l->krx : l->ktx, okm + 32, 32);
    vrt$$fill(okm, 0, sizeof okm);
    l->ctx = l->crx = 0;
}

/*
* Function: send_auth
*
* Description: The first encrypted message of this side of l: "AUTH" and the
*              hash of both hellos (f->m held).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       l          farm_link *  -               IN/OUT
*
* Side effects: Through queue_sealed: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void send_auth(vrt$$farm *f, farm_link *l)
{
    unsigned char m[36];
    vrt$$move(m, "AUTH", 4);
    vrt$$move(m + 4, l->transcript, 32);
    (void) queue_sealed(f, l, m, sizeof m);
}

/*
* Function: parse_hello
*
* Description: The fields of a hello h (n bytes). 0 if it is not one, or not of
*              version 1.
*
* Parameters:
*
*       Parameter  Datatype                const/volatile  Input/Output/Both
*       h          unsigned char *         const           IN
*       n          size_t                  -               IN
*       group      unsigned int *          -               OUT
*       from       unsigned int *          -               OUT
*       to         unsigned int *          -               OUT
*       name       char[FARM_NAMELEN + 1]  -               IN/OUT
*       inc        uint64_t *              -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int parse_hello(const unsigned char *h, size_t n, unsigned int *group, unsigned int *from, unsigned int *to,
                       char name[FARM_NAMELEN + 1], uint64_t *inc)
{
    farm_buf b = { (unsigned char *) h, 0, n, 0 };
    unsigned char magic[4], rnd[32];
    size_t nl;
    vrt$$fg_bytes(&b, magic, 4);
    if (vrt$$fg_u8(&b) != 1) return 0;
    *group = vrt$$fg_u8(&b);
    *group |= vrt$$fg_u8(&b) << 8;
    *from = vrt$$fg_u8(&b);
    *to = vrt$$fg_u8(&b);
    nl = vrt$$fg_str(&b, name, FARM_NAMELEN);
    *inc = vrt$$fg_u64(&b);
    vrt$$fg_bytes(&b, rnd, sizeof rnd);
    if (b.bad || b.n != n || vrt$$bcmp(magic, "VFRM", 4) != 0 || *from > FARM_MAXNODE || *to > FARM_MAXNODE)
        return 0;
    name[nl] = 0;
    return 1;
}

/*
* Function: on_hello_frame
*
* Description: The other side's hello on circuit l (f->m held). As acceptor:
*              the group number must be the farm's, the sender a node of the
*              configuration under its name that expects this node (or a node
*              that joins: id 0); a second circuit of the same node replaces
*              the first (it restarted). As dialer: the node at the other end
*              must be the one dialed. Then the keys and this side's AUTH.
*              Anything else: the circuit closes.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       l          farm_link *      -               IN/OUT
*       h          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: Through queue_raw, send_auth: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_hello_frame(vrt$$farm *f, farm_link *l, const unsigned char *h, size_t n)
{
    unsigned int group, from, to;
    char name[FARM_NAMELEN + 1];
    uint64_t inc;
    if (!parse_hello(h, n, &group, &from, &to, name, &inc) || group != f->group) {
        l->state = L_DEAD;
        return;
    }
    if (l->dialer) {
        if (from != l->peer || !vrt$$streq(name, f->node[from].name)) {
            l->state = L_DEAD;
            return;
        }
        derive_keys(l, f->key, l->my_hello, l->my_hello_len, h, n);
    } else {
        unsigned char fr[4 + sizeof l->my_hello];
        /* a node of the farm expects this node; one that joins knows no
         * id yet */
        if (from ? to != f->self : to != 0) {
            l->state = L_DEAD;
            return;
        }
        if (from) {
            if (from == f->self || !f->node[from].id || !vrt$$streq(name, f->node[from].name) ||
                (f->cut & FARM_BIT(from))) {
                l->state = L_DEAD;
                return;
            }
        }
        l->peer = from;
        if (!make_hello(l, f->group, f->self, from, f->node[f->self].name, f->incarnation)) {
            l->state = L_DEAD;
            return;
        }
        (void) queue_raw(f, l, fr, plain_frame(l->my_hello, l->my_hello_len, fr));
        derive_keys(l, f->key, h, n, l->my_hello, l->my_hello_len);
    }
    l->peer_inc = inc;
    l->state = L_AUTH;
    send_auth(f, l);
}

/*
* Function: on_auth_frame
*
* Description: The other side's AUTH on circuit l (f->m held): it opened, so it
*              knows the password; it carries the same hash of the hellos. The
*              circuit is up: for a node of the farm, it becomes that node's
*              circuit (a circuit it had before closes) and the connection
*              manager hears of it.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       l          farm_link *      -               IN/OUT
*       m          unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: Through link_kill, vrt$$farm_vc_up: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_auth_frame(vrt$$farm *f, farm_link *l, const unsigned char *m, size_t n)
{
    if (n != 36 || vrt$$bcmp(m, "AUTH", 4) != 0 || vrt$$bcmp(m + 4, l->transcript, 32) != 0) {
        l->state = L_DEAD;
        return;
    }
    l->state = L_UP;
    l->was_up = 1;
    if (l->peer) {
        farm_link *old = f->node[l->peer].link;
        if (old && old != l) link_kill(f, old);
        f->node[l->peer].link = l;
        vrt$$farm_vc_up(f, l->peer, l->peer_inc);
    }
}

/*
* Function: on_frame
*
* Description: One whole message from circuit l (f->m held), its length already
*              taken: in clear, the hello; otherwise it must open with the
*              circuit's key and the next counter - then AUTH, or a message for
*              the connection manager (a node of the farm) or the join (a node
*              that joins). One that does not open closes the circuit.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       l          farm_link *      -               IN/OUT
*       fr         unsigned char *  const           IN
*       n          size_t           -               IN
*
* Side effects: Through on_auth_frame, on_hello_frame, vrt$$farm_join_msg,
*               vrt$$farm_recv, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; starts, ends or controls processes and jobs; sends on
*               the network; signals events or other threads; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_frame(vrt$$farm *f, farm_link *l, const unsigned char *fr, size_t n)
{
    unsigned char nonce[12], len4[4], *pt;
    size_t pn;
    if (l->state == L_HELLO) {
        on_hello_frame(f, l, fr, n);
        return;
    }
    if (n < 16) {
        l->state = L_DEAD;
        return;
    }
    pn = n - 16;
    pt = (unsigned char *) vrt$$zalloc(f->zone, pn + 1);
    if (!pt) {
        l->state = L_DEAD;
        return;
    }
    len4[0] = (unsigned char) n;
    len4[1] = (unsigned char) (n >> 8);
    len4[2] = (unsigned char) (n >> 16);
    len4[3] = (unsigned char) (n >> 24);
    nonce_of(l->crx++, nonce);
    if (!vrt$$aead_open(l->krx, nonce, len4, 4, fr, pt, pn, fr + pn)) {
        l->state = L_DEAD;
    } else if (l->state == L_AUTH) {
        on_auth_frame(f, l, pt, pn);
    } else if (l->state == L_UP) {
        if (l->peer) vrt$$farm_recv(f, l->peer, pt, pn);
        else vrt$$farm_join_msg(f, l, pt, pn);
    }
    vrt$$zfree(f->zone, pt, pn + 1);
}

/* ---- the thread ------------------------------------------------------------ */

/*
* Function: link_new
*
* Description: A circuit for socket s (f->m held), linked into the node's list.
*              NULL without memory (the socket is closed then).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       s          sock_t        -               IN
*       dialer     int           -               IN
*       peer       unsigned int  -               IN
*       state      int           -               IN
*
* Side effects: Through vrt$$zalloc: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_link *link_new(vrt$$farm *f, sock_t s, int dialer, unsigned int peer, int state)
{
    farm_net *n = (farm_net *) f->net;
    farm_link *l = (farm_link *) vrt$$zalloc(f->zone, sizeof *l);
    if (!l) {
        sock_close(s);
        return NULL;
    }
    l->s = s;
    l->dialer = dialer;
    l->peer = peer;
    l->state = state;
    l->started = vrt$$mono_ms();
    l->next = n->links;
    n->links = l;
    return l;
}

/*
* Function: link_free
*
* Description: Closes circuit l and gives its memory back (f->m held; only the
*              thread does this).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       l          farm_link *  -               IN/OUT
*
* Side effects: Through vrt$$zfree: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void link_free(vrt$$farm *f, farm_link *l)
{
    while (l->oh) {
        obuf *b = l->oh;
        l->oh = b->next;
        vrt$$zfree(f->zone, b, b->size);
    }
    if (l->in) vrt$$zfree(f->zone, l->in, l->in_cap);
    sock_close(l->s);
    vrt$$fill(l->ktx, 0, sizeof l->ktx);
    vrt$$fill(l->krx, 0, sizeof l->krx);
    vrt$$zfree(f->zone, l, sizeof *l);
}

/*
* Function: link_read
*
* Description: Reads what circuit l has (f->m held) and works every whole
*              message in it; end of file or an error closes it. A message
*              longer than FARM_FRAMEMAX + 16 closes it too.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       l          farm_link *  -               IN/OUT
*
* Side effects: Through on_frame, vrt$$zalloc: changes g_default_once, g_reg
*               and t_zstatus; writes files, pipes or devices; starts, ends or
*               controls processes and jobs; sends on the network; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void link_read(vrt$$farm *f, farm_link *l)
{
    if (!l->in) {
        l->in_cap = FARM_FRAMEMAX + 64;
        l->in = (unsigned char *) vrt$$zalloc(f->zone, l->in_cap);
        if (!l->in) {
            l->state = L_DEAD;
            return;
        }
    }
    for (;;) {
        int k = (int) recv(l->s, (char *) l->in + l->in_n, (int) (l->in_cap - l->in_n), 0);
        size_t off = 0;
        if (k == 0) {
            l->state = L_DEAD;
            return;
        }
        if (k < 0) {
            int e = sock_err();
            if (e != E_AGAIN) l->state = L_DEAD;
            return;
        }
        l->in_n += (size_t) k;
        while (l->in_n - off >= 4 && l->state != L_DEAD) {
            const unsigned char *p = l->in + off;
            size_t fl = (size_t) p[0] | ((size_t) p[1] << 8) | ((size_t) p[2] << 16) | ((size_t) p[3] << 24);
            if (fl == 0 || fl > FARM_FRAMEMAX + 16 + 32) {
                l->state = L_DEAD;
                return;
            }
            if (l->in_n - off < 4 + fl) break;
            on_frame(f, l, p + 4, fl);
            off += 4 + fl;
        }
        if (off) {
            vrt$$move(l->in, l->in + off, l->in_n - off);
            l->in_n -= off;
        }
        if (l->state == L_DEAD) return;
    }
}

/*
* Function: link_write
*
* Description: Writes what circuit l has queued, as far as the socket takes it
*              (f->m held); an error closes it. A circuit that is closing and
*              has nothing left is dead.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       l          farm_link *  -               IN/OUT
*
* Side effects: Sends on the network (send).
*               Through vrt$$zfree: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void link_write(vrt$$farm *f, farm_link *l)
{
    while (l->oh) {
        obuf *b = l->oh;
        int k = (int) send(l->s, (const char *) b->d + b->off, (int) (b->n - b->off), SEND_FLAGS);
        if (k < 0) {
            if (sock_err() != E_AGAIN) l->state = L_DEAD;
            return;
        }
        b->off += (size_t) k;
        l->out_bytes -= (size_t) k;
        if (b->off < b->n) return;
        l->oh = b->next;
        if (!l->oh) l->ot = NULL;
        vrt$$zfree(f->zone, b, b->size);
    }
    if (l->state == L_CLOSING) l->state = L_DEAD;
}

/*
* Function: connected
*
* Description: Circuit l's connect finished (f->m held): if it worked, this
*              side's hello goes out; otherwise the circuit is dead and the
*              node is dialed again later.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       l          farm_link *  -               IN/OUT
*
* Side effects: Through queue_raw: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static void connected(vrt$$farm *f, farm_link *l)
{
    int e = 0;
    socklen_t el = sizeof e;
    unsigned char fr[4 + sizeof l->my_hello];
    if (getsockopt(l->s, SOL_SOCKET, SO_ERROR, (char *) &e, &el) != 0 || e != 0 ||
        !make_hello(l, f->group, f->self, l->peer, f->node[f->self].name, f->incarnation)) {
        l->state = L_DEAD;
        return;
    }
    (void) queue_raw(f, l, fr, plain_frame(l->my_hello, l->my_hello_len, fr));
    l->state = L_HELLO;
}

/*
* Function: wants_dial
*
* Description: Whether this node dials node k now (f->m held): the lower id
*              dials the higher, once per FARM_DIAL_MS, unless it has a circuit
*              to it or one under way, or the test cut it off.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   const           IN
*       k          unsigned int  -               IN
*       now        uint64_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wants_dial(const vrt$$farm *f, unsigned int k, uint64_t now)
{
    const farm_net *n = (const farm_net *) f->net;
    const farm_link *l;
    if (f->state == F_STOPPED || k <= f->self || !f->node[k].id || f->node[k].link || (f->cut & FARM_BIT(k)) || now < f->node[k].next_dial)
        return 0;
    for (l = n->links; l; l = l->next)
        if (l->peer == k && l->dialer && l->state != L_DEAD) return 0;
    return 1;
}

/*
* Function: VRT$THREAD_RTN
*
* Description: The circuits' thread of node f. Each round, under the node's
*              lock: the connection manager's clock, the nodes to dial; then,
*              without it, the dialing (name resolution can take time) and
*              poll() over the listening socket, the wake-up socket and every
*              circuit; then, under the lock again: new connections, reading,
*              writing, connects done, handshakes that took too long, and the
*              circuits that died are closed and freed. Ends when the node
*              stops; abruptly (a test's crash): without closing in order.
*
* Parameters:
*
*       Parameter   Datatype  const/volatile  Input/Output/Both
*       net_thread            -               IN
*       arg                   -               IN
*
* Side effects: Through connected, dial, link_free, link_kill, link_new,
*               link_read and 5 more: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; starts, ends or
*               controls processes and jobs; sends on the network; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static VRT$THREAD_RTN(net_thread, arg)
{
    vrt$$farm *f = (vrt$$farm *) arg;
    farm_net *n = (farm_net *) f->net;
    pfd_t *pf = NULL;
    farm_link **pl = NULL;
    size_t cap = 0;
    for (;;) {
        unsigned int dials[FARM_MAXNODE], nd = 0, i;
        char addrs[FARM_MAXNODE][FARM_ADDRLEN + 1];
        size_t np = 0, j;
        farm_link *l, **pp;
        uint64_t now;
        vrt$$mutex_lock(&f->m);
        if (n->stop) {
            vrt$$mutex_unlock(&f->m);
            break;
        }
        now = vrt$$mono_ms();
        vrt$$farm_tick(f, now);
        for (i = 1; i <= FARM_MAXNODE; i++)
            if (wants_dial(f, i, now)) {
                dials[nd] = i;
                vrt$$move(addrs[nd], f->node[i].addr, FARM_ADDRLEN + 1);
                f->node[i].next_dial = now + FARM_DIAL_MS;
                nd++;
            }
        vrt$$mutex_unlock(&f->m);
        for (i = 0; i < nd; i++) {
            sock_t s = dial(addrs[i]);
            if (s == BADSOCK) continue;
            vrt$$mutex_lock(&f->m);
            if (!link_new(f, s, 1, dials[i], L_CONNECTING)) {
                vrt$$mutex_unlock(&f->m);
                continue;
            }
            vrt$$mutex_unlock(&f->m);
        }
        vrt$$mutex_lock(&f->m);
        {
            size_t want = 2;
            for (l = n->links; l; l = l->next) want++;
            if (want > cap) {
                if (pf) vrt$$zfree(f->zone, pf, cap * sizeof *pf);
                if (pl) vrt$$zfree(f->zone, pl, cap * sizeof *pl);
                cap = want + 16;
                pf = (pfd_t *) vrt$$zalloc(f->zone, cap * sizeof *pf);
                pl = (farm_link **) vrt$$zalloc(f->zone, cap * sizeof *pl);
                if (!pf || !pl) {
                    vrt$$mutex_unlock(&f->m);
                    vrt$$sleep_ms(FARM_TICK_MS);
                    if (pf) vrt$$zfree(f->zone, pf, cap * sizeof *pf);
                    if (pl) vrt$$zfree(f->zone, pl, cap * sizeof *pl);
                    pf = NULL;
                    pl = NULL;
                    cap = 0;
                    continue;
                }
            }
        }
        vrt$$fill(pf, 0, cap * sizeof *pf);
        pf[np].fd = n->listen;
        pf[np].events = POLLIN;
        pl[np++] = NULL;
        pf[np].fd = n->wake;
        pf[np].events = POLLIN;
        pl[np++] = NULL;
        for (l = n->links; l; l = l->next) {
            if (l->state == L_DEAD) continue;
            pf[np].fd = l->s;
            pf[np].events = (short) (l->state == L_CONNECTING ? POLLOUT : (POLLIN | (l->oh ? POLLOUT : 0)));
            pl[np++] = l;
        }
        vrt$$mutex_unlock(&f->m);
        (void) do_poll(pf, np, FARM_TICK_MS);
        vrt$$mutex_lock(&f->m);
        if (n->stop) {
            vrt$$mutex_unlock(&f->m);
            break;
        }
        if (pf[0].revents & POLLIN) {
            for (;;) {
                sock_t s = accept(n->listen, NULL, NULL);
                if (s == BADSOCK) break;
                if (!sock_nonblock(s, 1)) {
                    sock_close(s);
                    continue;
                }
                (void) link_new(f, s, 0, 0, L_HELLO);
            }
        }
        if (pf[1].revents & POLLIN) {
            char buf[64];
            while (recv(n->wake, buf, sizeof buf, 0) > 0) {
            }
        }
        for (j = 2; j < np; j++) {
            l = pl[j];
            if (l->state == L_DEAD) continue;
            if (l->state == L_CONNECTING) {
                if (pf[j].revents & (POLLOUT | POLLERR | POLLHUP)) connected(f, l);
                continue;
            }
            if (pf[j].revents & (POLLIN | POLLHUP | POLLERR)) link_read(f, l);
            if (f->state == F_STOPPED && n->stop) break;
        }
        now = vrt$$mono_ms();
        for (l = n->links; l; l = l->next) {
            if (l->state != L_DEAD && l->oh) link_write(f, l);
            /* a handshake, or a close waiting for its queue to go out,
             * that takes longer: the circuit is closed */
            if (l->state != L_UP && l->state != L_DEAD && now - l->started > HELLO_TIMEOUT_MS) l->state = L_DEAD;
            if (l->peer && (f->cut & FARM_BIT(l->peer)) && l->state != L_DEAD) l->state = L_DEAD;
        }
        pp = &n->links;
        while (*pp) {
            l = *pp;
            if (l->state == L_DEAD) {
                link_kill(f, l);
                l->state = L_DEAD;
                *pp = l->next;
                link_free(f, l);
            } else {
                pp = &l->next;
            }
        }
        vrt$$mutex_unlock(&f->m);
    }
    vrt$$mutex_lock(&f->m);
    while (n->links) {
        farm_link *l = n->links;
        n->links = l->next;
        if (!n->abrupt) link_kill(f, l);
        if (l->peer && f->node[l->peer].link == l) f->node[l->peer].link = NULL;
        link_free(f, l);
    }
    if (pf) vrt$$zfree(f->zone, pf, cap * sizeof *pf);
    if (pl) vrt$$zfree(f->zone, pl, cap * sizeof *pl);
    n->running = 0;
    vrt$$cond_broadcast(&f->cv);
    vrt$$mutex_unlock(&f->m);
    VRT$THREAD_END;
}

/*
* Function: vrt$$net_start
*
* Description: Starts the circuits of node f: listening on its address, the
*              wake-up socket, the thread. SS$_NOLISTENER if the address cannot
*              be bound (taken, or not this server's), SS$_INSFMEM.
*
* Parameters:
*
*       Parameter    Datatype     const/volatile  Input/Output/Both
*       f            vrt$$farm *  -               IN/OUT
*       listen_addr  char *       const           IN
*
* Side effects: Changes g_net_once.
*               Through vrt$$thread_start, vrt$$zalloc, vrt$$zfree,
*               wake_socket: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; starts threads; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$net_start(vrt$$farm *f, const char *listen_addr)
{
    farm_net *n;
    vrt$$once(&g_net_once, net_init_once);
    n = (farm_net *) vrt$$zalloc(f->zone, sizeof *n);
    if (!n) return SS$_INSFMEM;
    n->listen = listen_on(listen_addr);
    n->wake = wake_socket();
    if (n->listen == BADSOCK || n->wake == BADSOCK) {
        sock_close(n->listen);
        sock_close(n->wake);
        vrt$$zfree(f->zone, n, sizeof *n);
        return SS$_NOLISTENER;
    }
    n->running = 1;
    vrt$$mutex_lock(&f->m);
    f->net = n;
    vrt$$mutex_unlock(&f->m);
    if (!vrt$$thread_start(net_thread, f)) {
        vrt$$mutex_lock(&f->m);
        f->net = NULL;
        vrt$$mutex_unlock(&f->m);
        sock_close(n->listen);
        sock_close(n->wake);
        vrt$$zfree(f->zone, n, sizeof *n);
        return SS$_INSFMEM;
    }
    return SS$_NORMAL;
}

/*
* Function: vrt$$net_stop
*
* Description: Stops the circuits of node f and waits for the thread. abrupt:
*              as a crash - nothing more is written; the others see the
*              connections break.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       abrupt     int          -               IN
*
* Side effects: Through vrt$$net_wake, vrt$$zfree: changes g_default_once and
*               g_reg; writes files, pipes or devices; sends on the network;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$net_stop(vrt$$farm *f, int abrupt)
{
    farm_net *n = (farm_net *) f->net;
    if (!n) return;
    vrt$$mutex_lock(&f->m);
    n->stop = 1;
    n->abrupt = abrupt;
    vrt$$mutex_unlock(&f->m);
    vrt$$net_wake(f);
    vrt$$mutex_lock(&f->m);
    while (n->running) vrt$$cond_wait(&f->cv, &f->m);
    f->net = NULL;
    vrt$$mutex_unlock(&f->m);
    sock_close(n->listen);
    sock_close(n->wake);
    vrt$$zfree(f->zone, n, sizeof *n);
}

/* ---- joining: a node that is not in the farm yet ----------------------- */

/*
* Function: wait_io
*
* Description: Waits until socket s can be read (events POLLIN) or written
*              (POLLOUT), at most until deadline (mono ms). 1 if it can.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          sock_t    -               IN
*       events     short     -               IN
*       deadline   uint64_t  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int wait_io(sock_t s, short events, uint64_t deadline)
{
    for (;;) {
        pfd_t p;
        uint64_t now = vrt$$mono_ms();
        int r;
        if (now >= deadline) return 0;
        vrt$$fill(&p, 0, sizeof p);
        p.fd = s;
        p.events = events;
        r = do_poll(&p, 1, (int) (deadline - now > 1000 ? 1000 : deadline - now));
        if (r > 0) return 1;
        if (r < 0) return 0;
    }
}

/*
* Function: send_all
*
* Description: Writes n bytes at p on the non-blocking socket s, waiting until
*              deadline. 1 if all went out.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       s          sock_t           -               IN
*       p          unsigned char *  const           IN
*       n          size_t           -               IN
*       deadline   uint64_t         -               IN
*
* Side effects: Sends on the network (send).
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static int send_all(sock_t s, const unsigned char *p, size_t n, uint64_t deadline)
{
    while (n) {
        int k = (int) send(s, (const char *) p, (int) n, SEND_FLAGS);
        if (k < 0) {
            if (sock_err() != E_AGAIN || !wait_io(s, POLLOUT, deadline)) return 0;
            continue;
        }
        p += k;
        n -= (size_t) k;
    }
    return 1;
}

/*
* Function: recv_frame
*
* Description: Reads one whole message from s (its length, then the rest) into
*              buf (cap bytes), waiting until deadline. Its length, 0 on error,
*              end of file or time out.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       s          sock_t           -               IN
*       buf        unsigned char *  -               IN/OUT
*       cap        size_t           -               IN
*       deadline   uint64_t         -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t recv_frame(sock_t s, unsigned char *buf, size_t cap, uint64_t deadline)
{
    unsigned char len4[4];
    size_t have = 0, want = 4, fl = 0;
    unsigned char *dst = len4;
    for (;;) {
        int k = (int) recv(s, (char *) dst + have, (int) (want - have), 0);
        if (k == 0) return 0;
        if (k < 0) {
            if (sock_err() != E_AGAIN || !wait_io(s, POLLIN, deadline)) return 0;
            continue;
        }
        have += (size_t) k;
        if (have < want) continue;
        if (dst == len4) {
            fl = (size_t) len4[0] | ((size_t) len4[1] << 8) | ((size_t) len4[2] << 16) | ((size_t) len4[3] << 24);
            if (fl == 0 || fl > cap) return 0;
            dst = buf;
            have = 0;
            want = fl;
            continue;
        }
        return fl;
    }
}

/*
* Function: vrt$$net_join
*
* Description: The join of a node that is not in the farm (VRT$FARM_JOIN):
*              connects to member, the handshake as node 0 with the cluster
*              group number and the farm key, sends msg (M_JOIN) and returns
*              the answer (M_JOINED, decrypted) in reply. SS$_NOLISTENER: no
*              connection; SS$_NOPRIV: the member closed the circuit or its
*              messages do not open - the group number or the password is
*              wrong; SS$_TIMEOUT.
*
* Parameters:
*
*       Parameter  Datatype                    const/volatile  Input/Output/Both
*       member     char *                      const           IN
*       self_name  char *                      const           IN
*       group      unsigned int                -               IN
*       key        unsigned char[FARM_KEYLEN]  const           IN
*       msg        unsigned char *             const           IN
*       len        size_t                      -               IN
*       reply      unsigned char *             -               OUT
*       cap        size_t                      -               IN
*       rlen       size_t *                    -               OUT
*
* Side effects: Changes g_net_once.
*               Through dial, send_all, vrt$$named_zone, vrt$$zalloc,
*               vrt$$zfree: changes g_default_once, g_fatal_entered, g_named,
*               g_reg, g_strzone_once, g_zones and t_zstatus; writes files,
*               pipes or devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm's circuits)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$net_join(const char *member, const char *self_name, unsigned int group,
                           const unsigned char key[FARM_KEYLEN], const unsigned char *msg, size_t len,
                           unsigned char *reply, size_t cap, size_t *rlen)
{
    farm_link l;
    unsigned char fr[4 + sizeof l.my_hello], in[200], m[64], nonce[12], *buf, *rq;
    uint64_t deadline = vrt$$mono_ms() + 10000, inc = 0;
    unsigned int g, from, to, st = SS$_NOPRIV, z = vrt$$named_zone("VRT$FARM_ZONE", LIB$K_VM_FIRST_FIT, 0, 64);
    char name[FARM_NAMELEN + 1];
    size_t n, bl = cap + 64, ql = 4 + len + 16;
    sock_t s;
    *rlen = 0;
    if (!z) return SS$_INSFMEM;
    vrt$$once(&g_net_once, net_init_once);
    vrt$$fill(&l, 0, sizeof l);
    s = dial(member);
    if (s == BADSOCK || !wait_io(s, POLLOUT, deadline)) {
        sock_close(s);
        return SS$_NOLISTENER;
    }
    {
        int e = 0;
        socklen_t el = sizeof e;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *) &e, &el) != 0 || e != 0) {
            sock_close(s);
            return SS$_NOLISTENER;
        }
    }
    l.dialer = 1;
    if (!make_hello(&l, group, 0, 0, self_name, inc) ||
        !send_all(s, fr, plain_frame(l.my_hello, l.my_hello_len, fr), deadline)) {
        sock_close(s);
        return SS$_NOLISTENER;
    }
    /* a member of another group closes the connection instead of
     * answering: for the caller, the group number or password is wrong */
    n = recv_frame(s, in, sizeof in, deadline);
    if (!n || !parse_hello(in, n, &g, &from, &to, name, &inc) || g != group || from == 0) {
        sock_close(s);
        return SS$_NOPRIV;
    }
    derive_keys(&l, key, l.my_hello, l.my_hello_len, in, n);
    buf = (unsigned char *) vrt$$zalloc(z, bl);
    rq = (unsigned char *) vrt$$zalloc(z, ql);
    if (!buf || !rq) {
        if (buf) vrt$$zfree(z, buf, bl);
        if (rq) vrt$$zfree(z, rq, ql);
        sock_close(s);
        return SS$_INSFMEM;
    }
    /* this side's AUTH, then the request, both sealed */
    {
        unsigned char a[36], out[4 + 36 + 16];
        uint32_t al = 36 + 16, rl = (uint32_t) (len + 16);
        int i, ok;
        vrt$$move(a, "AUTH", 4);
        vrt$$move(a + 4, l.transcript, 32);
        for (i = 0; i < 4; i++) out[i] = (unsigned char) (al >> (8 * i));
        nonce_of(l.ctx++, nonce);
        vrt$$aead_seal(l.ktx, nonce, out, 4, a, out + 4, 36, out + 40);
        for (i = 0; i < 4; i++) rq[i] = (unsigned char) (rl >> (8 * i));
        nonce_of(l.ctx++, nonce);
        vrt$$aead_seal(l.ktx, nonce, rq, 4, msg, rq + 4, len, rq + 4 + len);
        ok = send_all(s, out, sizeof out, deadline) && send_all(s, rq, ql, deadline);
        if (!ok) st = SS$_NOLISTENER;
    }
    /* the member's AUTH proves it has the password too; then the answer:
     * the farm adds the node with its next transition */
    if (st == SS$_NOPRIV) {
        unsigned char len4[4];
        n = recv_frame(s, buf, bl, deadline);
        len4[0] = (unsigned char) n;
        len4[1] = (unsigned char) (n >> 8);
        len4[2] = (unsigned char) (n >> 16);
        len4[3] = (unsigned char) (n >> 24);
        nonce_of(l.crx++, nonce);
        if (n == 36 + 16 && vrt$$aead_open(l.krx, nonce, len4, 4, buf, m, 36, buf + 36) &&
            vrt$$bcmp(m, "AUTH", 4) == 0 && vrt$$bcmp(m + 4, l.transcript, 32) == 0) {
            n = recv_frame(s, buf, bl, vrt$$mono_ms() + FARM_JOIN_MS + 5000);
            if (n == 0) {
                st = SS$_TIMEOUT;
            } else if (n >= 16 && n - 16 <= cap) {
                len4[0] = (unsigned char) n;
                len4[1] = (unsigned char) (n >> 8);
                len4[2] = (unsigned char) (n >> 16);
                len4[3] = (unsigned char) (n >> 24);
                nonce_of(l.crx++, nonce);
                if (vrt$$aead_open(l.krx, nonce, len4, 4, buf, reply, n - 16, buf + n - 16)) {
                    *rlen = n - 16;
                    st = SS$_NORMAL;
                }
            }
        }
    }
    vrt$$fill(&l, 0, sizeof l);
    vrt$$zfree(z, buf, bl);
    vrt$$zfree(z, rq, ql);
    sock_close(s);
    return st;
}
