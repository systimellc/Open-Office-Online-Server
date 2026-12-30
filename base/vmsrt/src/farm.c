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
 * farm.c - the connection manager of the farm (vrt_farm.h has the OpenVMS
 * Cluster definitions it follows): the configuration, the membership and
 * its state transitions, quorum and the quorum hang, CLUEXIT, the joining
 * of nodes, and the farm's routines (VRT$FARM_*).
 *
 * The configuration is text, the same on every node, versioned:
 *
 *   group=1234;expected_votes=3;recnxinterval=20;timvcfail=1600;version=2;
 *   node=1,SRV1,10.0.0.1:7171,1;node=2,SRV2,10.0.0.2:7171,1;...
 *
 * group the cluster group number, the times in VMS units (seconds, 1/100
 * s), node: id, name, address, VOTES. The program keeps it (the save
 * routine is called whenever it changes; with an empty text when this
 * node was removed from the farm) and hands it to VRT$FARM_START; the
 * cluster password is kept apart, as VMS keeps CLUSTER_AUTHORIZE.DAT.
 * VOTES and EXPECTED_VOTES are not chosen by anyone: cfg_balance sets them
 * with every change (vrt_farm.h).
 *
 * Every node has the whole configuration, so a node joins through any
 * member, leaves through any member, and after a restart finds the others
 * by itself: there is no master node to name.
 *
 * A state transition (vrt_farm.h): the coordinator - the node with the
 * lowest id among those that reach each other - proposes the transition
 * number and the members, every proposed member accepts it only if it
 * reaches all of them itself and has not accepted a higher number, and
 * the coordinator commits once all have accepted. Two coordinators with
 * different views cannot both succeed: each proposal needs the votes of a
 * quorum, two quorums share a node, and that node accepts only the higher
 * number. A member that accepted stops all lock activity (F_TRANSITION)
 * until the commit; the lock manager then rebuilds (farm_lock.c).
 */
#include "vrt_farm.h"
#include <stdlib.h>
#ifndef _WIN32
#include <unistd.h>
#endif

static vrt$$mutex   g_dm = VRT$MUTEX_INITIALIZER;   /* g_farm, g_fzone      */
static vrt$$farm   *g_farm;                         /* the process's node   */
static unsigned int g_fzone;                        /* VRT$FARM_ZONE        */

/* a program's request to add a node to the farm or remove one, held by the
 * member it reached until the change is made (join_tick) */
typedef struct farm_joinreq {
    struct farm_joinreq *next;
    void                *jl;          /* the circuit of the node joining    */
    char                 name[FARM_NAMELEN + 1];
    char                 addr[FARM_ADDRLEN + 1];
    int                  leave;       /* M_LEAVE: remove the node name      */
    uint64_t             deadline;
    uint64_t             next_ask;
} farm_joinreq;

static void join_answer(vrt$$farm *f, void *jl, unsigned int status, unsigned int id);
static size_t show_text(vrt$$farm *f, char *t, size_t cap);
static void join_reply(vrt$$farm *f, void *jl, unsigned int status, unsigned int id, const char *text, size_t n);

/* ---- numbers on a circuit ----------------------------------------------- */

/*
* Function: vrt$$fb_u8
*
* Description: Appends the byte v to b; sets b->bad instead if it does not fit.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       b          farm_buf *    -               IN/OUT
*       v          unsigned int  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fb_u8(farm_buf *b, unsigned int v)
{
    if (b->bad || b->n + 1 > b->cap) {
        b->bad = 1;
        return;
    }
    b->p[b->n++] = (unsigned char) v;
}

/*
* Function: vrt$$fb_u32
*
* Description: Appends v to b, little-endian, byte by byte.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*       v          uint32_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fb_u32(farm_buf *b, uint32_t v)
{
    int i;
    for (i = 0; i < 4; i++) vrt$$fb_u8(b, (v >> (8 * i)) & 0xFFu);
}

/*
* Function: vrt$$fb_u64
*
* Description: Appends v to b, little-endian, byte by byte.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*       v          uint64_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fb_u64(farm_buf *b, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) vrt$$fb_u8(b, (unsigned int) ((v >> (8 * i)) & 0xFFu));
}

/*
* Function: vrt$$fb_bytes
*
* Description: Appends n bytes at p to b.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*       p          void *      const           IN
*       n          size_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fb_bytes(farm_buf *b, const void *p, size_t n)
{
    if (b->bad || n > b->cap - b->n) {
        b->bad = 1;
        return;
    }
    if (n) vrt$$move(b->p + b->n, p, n);
    b->n += n;
}

/*
* Function: vrt$$fb_str
*
* Description: Appends a counted string: its length as 16 bits, then its n
*              bytes.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*       p          void *      const           IN
*       n          size_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fb_str(farm_buf *b, const void *p, size_t n)
{
    if (n > 0xFFFFu) {
        b->bad = 1;
        return;
    }
    vrt$$fb_u8(b, (unsigned int) (n & 0xFFu));
    vrt$$fb_u8(b, (unsigned int) (n >> 8));
    vrt$$fb_bytes(b, p, n);
}

/*
* Function: vrt$$fg_u8
*
* Description: The next byte of b; 0 and b->bad past its end.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$fg_u8(farm_buf *b)
{
    if (b->bad || b->n + 1 > b->cap) {
        b->bad = 1;
        return 0;
    }
    return b->p[b->n++];
}

/*
* Function: vrt$$fg_u32
*
* Description: The next 32-bit number of b, little-endian.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
uint32_t vrt$$fg_u32(farm_buf *b)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < 4; i++) v |= (uint32_t) vrt$$fg_u8(b) << (8 * i);
    return v;
}

/*
* Function: vrt$$fg_u64
*
* Description: The next 64-bit number of b, little-endian.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t vrt$$fg_u64(farm_buf *b)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++) v |= (uint64_t) vrt$$fg_u8(b) << (8 * i);
    return v;
}

/*
* Function: vrt$$fg_bytes
*
* Description: The next n bytes of b, to p.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*       p          void *      -               IN/OUT
*       n          size_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$fg_bytes(farm_buf *b, void *p, size_t n)
{
    if (b->bad || n > b->cap - b->n) {
        b->bad = 1;
        vrt$$fill(p, 0, n);
        return;
    }
    if (n) vrt$$move(p, b->p + b->n, n);
    b->n += n;
}

/*
* Function: vrt$$fg_str
*
* Description: The next counted string of b into p (at most cap bytes; a longer
*              one sets b->bad). Its length.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       b          farm_buf *  -               IN/OUT
*       p          void *      -               IN/OUT
*       cap        size_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t vrt$$fg_str(farm_buf *b, void *p, size_t cap)
{
    size_t n = vrt$$fg_u8(b);
    n |= (size_t) vrt$$fg_u8(b) << 8;
    if (b->bad || n > cap) {
        b->bad = 1;
        return 0;
    }
    vrt$$fg_bytes(b, p, n);
    return b->bad ? 0 : n;
}

/* ---- names, addresses, the password ----------------------------------- */

/*
* Function: norm_name
*
* Description: A node name as the farm keeps it: 1 to FARM_NAMELEN characters,
*              letters (made upper case, as SCSNODE), digits, '-', '_' and '$',
*              NUL-terminated in out. 1 if the name is one, 0 if not.
*
* Parameters:
*
*       Parameter  Datatype                const/volatile  Input/Output/Both
*       in         char *                  const           IN
*       n          size_t                  -               IN
*       out        char[FARM_NAMELEN + 1]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int norm_name(const char *in, size_t n, char out[FARM_NAMELEN + 1])
{
    size_t i;
    if (n == 0 || n > FARM_NAMELEN) return 0;
    for (i = 0; i < n; i++) {
        char c = in[i];
        if (c >= 'a' && c <= 'z') c = (char) (c - 'a' + 'A');
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '$')) return 0;
        out[i] = c;
    }
    out[n] = 0;
    return 1;
}

/*
* Function: addr_ok
*
* Description: Whether a is an address of a node: host:port or [IPv6]:port, 1
*              to FARM_ADDRLEN printable characters without the separators of
*              the configuration (';', ',', '='), the port 1..65535.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       a          char *    const           IN
*       n          size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int addr_ok(const char *a, size_t n)
{
    size_t i, colon = 0;
    unsigned long port = 0;
    if (n < 3 || n > FARM_ADDRLEN) return 0;
    for (i = 0; i < n; i++) {
        if (a[i] <= ' ' || a[i] > '~' || a[i] == ';' || a[i] == ',' || a[i] == '=') return 0;
        if (a[i] == ':') colon = i;
    }
    if (colon == 0 || colon + 1 >= n || n - colon - 1 > 5) return 0;
    for (i = colon + 1; i < n; i++) {
        if (a[i] < '0' || a[i] > '9') return 0;
        port = port * 10 + (unsigned long) (a[i] - '0');
    }
    return port >= 1 && port <= 65535;
}

/*
* Function: norm_password
*
* Description: The cluster password as the farm uses it: 1 to 31 characters of
*              letters (made upper case: VMS takes the password regardless of
*              case), digits, '$' and '_', NUL-terminated in out. Its length, 0
*              if it is not one.
*
* Parameters:
*
*       Parameter  Datatype               const/volatile  Input/Output/Both
*       in         char *                 const           IN
*       n          size_t                 -               IN
*       out        char[FARM_PWDLEN + 1]  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t norm_password(const char *in, size_t n, char out[FARM_PWDLEN + 1])
{
    size_t i;
    if (n == 0 || n > FARM_PWDLEN) return 0;
    for (i = 0; i < n; i++) {
        char c = in[i];
        if (c >= 'a' && c <= 'z') c = (char) (c - 'a' + 'A');
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '$' || c == '_')) return 0;
        out[i] = c;
    }
    out[n] = 0;
    return n;
}

/*
* Function: vrt$$farm_key
*
* Description: The farm key from the cluster group number and the cluster
*              password (HKDF-SHA256, the group number in the salt): every
*              circuit's keys are derived from it (farm_net.c). Two farms with
*              the same password and different group numbers have different
*              keys.
*
* Parameters:
*
*       Parameter  Datatype                    const/volatile  Input/Output/Both
*       group      unsigned int                -               IN
*       password   char *                      const           IN
*       plen       size_t                      -               IN
*       key        unsigned char[FARM_KEYLEN]  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_key(unsigned int group, const char *password, size_t plen, unsigned char key[FARM_KEYLEN])
{
    static const char info[] = "VMSRT cluster password";
    unsigned char salt[21];
    vrt$$move(salt, "VMSRT cluster group ", 19);
    salt[19] = (unsigned char) (group & 0xFFu);
    salt[20] = (unsigned char) (group >> 8);
    vrt$$hkdf_sha256(password, plen, salt, sizeof salt, info, sizeof info - 1, key, FARM_KEYLEN);
}

/* ---- the configuration ------------------------------------------------------ */

typedef struct {
    unsigned int group, expected, recnx, timvcfail, version;
    unsigned int nnodes;
    struct {
        unsigned int id, votes;
        char         name[FARM_NAMELEN + 1];
        char         addr[FARM_ADDRLEN + 1];
    } node[FARM_MAXNODE + 1];
} farm_cfg;

/*
* Function: zone_get
*
* Description: The zone of the farm's memory (VRT$FARM_ZONE), created on first
*              use.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_dm.
*               Through vrt$$named_zone: changes g_default_once,
*               g_fatal_entered, g_named, g_reg, g_strzone_once and g_zones;
*               writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int zone_get(void)
{
    vrt$$mutex_lock(&g_dm);
    if (!g_fzone) g_fzone = vrt$$named_zone("VRT$FARM_ZONE", LIB$K_VM_FIRST_FIT, 0, 64);
    vrt$$mutex_unlock(&g_dm);
    return g_fzone;
}

/*
* Function: num
*
* Description: The decimal number of the n characters at p, at most max; 0 and
*              *ok cleared if they are not one.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       p          char *        const           IN
*       n          size_t        -               IN
*       max        unsigned int  -               IN
*       ok         int *         -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int num(const char *p, size_t n, unsigned int max, int *ok)
{
    uint64_t v = 0;
    size_t i;
    if (n == 0 || n > 10) {
        *ok = 0;
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') {
            *ok = 0;
            return 0;
        }
        v = v * 10 + (uint64_t) (p[i] - '0');
    }
    if (v > max) {
        *ok = 0;
        return 0;
    }
    return (unsigned int) v;
}

/*
* Function: cfg_parse
*
* Description: Reads the configuration text t (n bytes) into c and checks it: a
*              cluster group number 1..4095, EXPECTED_VOTES odd and the votes
*              of the nodes (cfg_balance), every node once with a valid id,
*              name, address and VOTES 0 or 1, RECNXINTERVAL and TIMVCFAIL in
*              range. SS$_NORMAL, or SS$_BADPARAM with c not to be used.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       t          char *      const           IN
*       n          size_t      -               IN
*       c          farm_cfg *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int cfg_parse(const char *t, size_t n, farm_cfg *c)
{
    size_t i = 0;
    int ok = 1;
    unsigned int votes = 0, k;
    vrt$$fill(c, 0, sizeof *c);
    c->recnx = 20;
    c->timvcfail = 1600;
    while (i < n && ok) {
        size_t s = i, eq, e;
        while (i < n && t[i] != ';') i++;
        e = i++;
        for (eq = s; eq < e && t[eq] != '='; eq++) {
        }
        if (eq == e) {
            ok = 0;
            break;
        }
#define KEY(w) (eq - s == sizeof(w) - 1 && vrt$$bcmp(t + s, w, sizeof(w) - 1) == 0)
        if (KEY("group")) c->group = num(t + eq + 1, e - eq - 1, 4095, &ok);
        else if (KEY("expected_votes")) c->expected = num(t + eq + 1, e - eq - 1, FARM_MAXNODE, &ok);
        else if (KEY("recnxinterval")) c->recnx = num(t + eq + 1, e - eq - 1, 32767, &ok);
        else if (KEY("timvcfail")) c->timvcfail = num(t + eq + 1, e - eq - 1, 65535, &ok);
        else if (KEY("version")) c->version = num(t + eq + 1, e - eq - 1, 0x7FFFFFFFu, &ok);
        else if (KEY("node")) {
            /* id,NAME,ADDR,VOTES */
            size_t f[5], nf = 0, j;
            unsigned int id;
            f[nf++] = eq + 1;
            for (j = eq + 1; j < e && nf < 5; j++)
                if (t[j] == ',') f[nf++] = j + 1;
            if (nf != 4) {
                ok = 0;
                break;
            }
            f[4] = e + 1;
            id = num(t + f[0], f[1] - f[0] - 1, FARM_MAXNODE, &ok);
            if (!ok || id == 0 || c->node[id].id) {
                ok = 0;
                break;
            }
            c->node[id].id = id;
            if (!norm_name(t + f[1], f[2] - f[1] - 1, c->node[id].name) || !addr_ok(t + f[2], f[3] - f[2] - 1)) {
                ok = 0;
                break;
            }
            vrt$$move(c->node[id].addr, t + f[2], f[3] - f[2] - 1);
            c->node[id].addr[f[3] - f[2] - 1] = 0;
            c->node[id].votes = num(t + f[3], f[4] - f[3] - 1, 1, &ok);
            votes += c->node[id].votes;
            c->nnodes++;
        } else {
            ok = 0;
        }
#undef KEY
    }
    if (!ok || c->group == 0 || c->expected == 0 || (c->expected & 1u) == 0 || votes != c->expected ||
        c->nnodes == 0 || c->recnx < 1 || c->timvcfail < 100)
        return SS$_BADPARAM;
    /* two nodes of one name would be one node to the operator */
    for (k = 1; k <= FARM_MAXNODE; k++) {
        unsigned int j;
        if (!c->node[k].id) continue;
        for (j = k + 1; j <= FARM_MAXNODE; j++)
            if (c->node[j].id && vrt$$streq(c->node[k].name, c->node[j].name)) return SS$_BADPARAM;
    }
    return SS$_NORMAL;
}

/*
* Function: cfg_nodes
*
* Description: The nodes of configuration c.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          farm_cfg *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_set cfg_nodes(const farm_cfg *c)
{
    farm_set s = 0;
    unsigned int k;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (c->node[k].id) s |= FARM_BIT(k);
    return s;
}

/*
* Function: cfg_votes
*
* Description: The votes of the nodes in s under configuration c.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          farm_cfg *  const           IN
*       s          farm_set    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int cfg_votes(const farm_cfg *c, farm_set s)
{
    unsigned int k, v = 0;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if ((s & FARM_BIT(k)) && c->node[k].id) v += c->node[k].votes;
    return v;
}

/*
* Function: cfg_quorum
*
* Description: QUORUM under configuration c for the members s: (the higher of
*              EXPECTED_VOTES and their votes, + 2) / 2, rounded down - VMS's
*              (VOTES + 2) / 2 of the running cluster, never below its estimate
*              (EXPECTED_VOTES + 2) / 2 at the start (vrt_farm.h): c's
*              EXPECTED_VOTES changes only with a node that joins or leaves, so
*              a node that is lost lowers it for nobody.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          farm_cfg *  const           IN
*       s          farm_set    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-20  Bruli       Claude       Described as VMS has it: (VOTES + 2) / 2 running, the estimate at the start
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int cfg_quorum(const farm_cfg *c, farm_set s)
{
    unsigned int e = c->expected, v = cfg_votes(c, s);
    if (v > e) e = v;
    return (e + 2) / 2;
}

/*
* Function: cfg_balance
*
* Description: Sets VOTES and EXPECTED_VOTES of configuration c (the farm's own
*              rule, vrt_farm.h): every node votes, except - with an even
*              number of nodes - the one with the highest id; EXPECTED_VOTES is
*              the number of voting nodes, so always odd. The highest id is
*              mostly the node that joined last: the nodes that have been in
*              the farm longest keep their votes.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          farm_cfg *  -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cfg_balance(farm_cfg *c)
{
    unsigned int k, n = 0, last = 0;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (c->node[k].id) {
            c->node[k].votes = 1;
            last = k;
            n++;
        }
    c->nnodes = n;
    if (n && (n & 1u) == 0) {
        c->node[last].votes = 0;
        n--;
    }
    c->expected = n;
}

/*
* Function: cfg_write
*
* Description: The configuration c as text into out (cap bytes). Its length, 0
*              if it does not fit.
*
* Parameters:
*
*       Parameter  Datatype    const/volatile  Input/Output/Both
*       c          farm_cfg *  const           IN
*       out        char *      -               IN/OUT
*       cap        size_t      -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-28  Bruli       Claude       The text put together in lines of VMSRT's own, not by snprintf
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t cfg_write(const farm_cfg *c, char *out, size_t cap)
{
    /* The text, byte for byte what snprintf made of it - the nodes of a
     * farm send it to each other, and a node keeps it and reads it again:
     *
     *   group=<n>;expected_votes=<n>;recnxinterval=<n>;timvcfail=<n>;version=<n>
     *   ;node=<id>,<name>,<address>,<votes>        for every node, by its id
     *
     * every number in decimal, nothing padded. Each of the two pieces is
     * put together in a line and added to out whole or not at all; a piece
     * is far shorter than a line (the longest: a node's, with a name of
     * FARM_NAMELEN and an address of FARM_ADDRLEN bytes), so no line cuts
     * one. */
    vrt$$line l;
    size_t n = 0;
    unsigned int k;
    int fits;
    l.n = 0;
    vrt$$line_text(&l, "group=");
    vrt$$line_num(&l, c->group, 10);
    vrt$$line_text(&l, ";expected_votes=");
    vrt$$line_num(&l, c->expected, 10);
    vrt$$line_text(&l, ";recnxinterval=");
    vrt$$line_num(&l, c->recnx, 10);
    vrt$$line_text(&l, ";timvcfail=");
    vrt$$line_num(&l, c->timvcfail, 10);
    vrt$$line_text(&l, ";version=");
    vrt$$line_num(&l, c->version, 10);
    fits = vrt$$line_put(&l, out, cap);
    if (fits) n = l.n;
    for (k = 1; k <= FARM_MAXNODE && fits; k++) {
        if (!c->node[k].id) continue;
        l.n = 0;
        vrt$$line_text(&l, ";node=");
        vrt$$line_num(&l, k, 10);
        vrt$$line_text(&l, ",");
        vrt$$line_text(&l, c->node[k].name);
        vrt$$line_text(&l, ",");
        vrt$$line_text(&l, c->node[k].addr);
        vrt$$line_text(&l, ",");
        vrt$$line_num(&l, c->node[k].votes, 10);
        fits = vrt$$line_put(&l, out + n, cap - n);
        if (fits) n += l.n;
    }
    return fits ? n : 0;
}

/*
* Function: cfg_of
*
* Description: The configuration f has now, as a farm_cfg.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       c          farm_cfg *   -               IN/OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cfg_of(const vrt$$farm *f, farm_cfg *c)
{
    unsigned int k;
    vrt$$fill(c, 0, sizeof *c);
    c->group = f->group;
    c->expected = f->expected_votes;
    c->recnx = f->recnxinterval;
    c->timvcfail = f->timvcfail;
    c->version = f->cfg_version;
    for (k = 1; k <= FARM_MAXNODE; k++) {
        if (!f->node[k].id) continue;
        c->node[k].id = k;
        c->node[k].votes = f->node[k].votes;
        vrt$$move(c->node[k].name, f->node[k].name, sizeof c->node[k].name);
        vrt$$move(c->node[k].addr, f->node[k].addr, sizeof c->node[k].addr);
        c->nnodes++;
    }
}

/*
* Function: vrt$$farm_cfg_text
*
* Description: The configuration f has now, as text into out (cap bytes). Its
*              length, 0 if it does not fit.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       out        char *       -               IN/OUT
*       cap        size_t       -               IN
*
* Side effects: Through vrt$$zalloc, vrt$$zfree: changes g_default_once, g_reg
*               and t_zstatus; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
size_t vrt$$farm_cfg_text(const vrt$$farm *f, char *out, size_t cap)
{
    farm_cfg *c = (farm_cfg *) vrt$$zalloc(f->zone, sizeof *c);
    size_t n;
    if (!c) return 0;
    cfg_of(f, c);
    n = cfg_write(c, out, cap);
    vrt$$zfree(f->zone, c, sizeof *c);
    return n;
}

/*
* Function: cfg_apply
*
* Description: Takes the configuration c over into f (f->m held): the farm's
*              parameters, and the nodes - a node that stays keeps its circuit
*              and what is known of it; a node that is no longer in the
*              configuration loses its circuit once the messages queued for it
*              are out (vrt$$net_retire: the commit that removed it).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               OUT
*       c          farm_cfg *   const           IN
*
* Side effects: Through vrt$$net_retire: sends on the network.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cfg_apply(vrt$$farm *f, const farm_cfg *c)
{
    unsigned int k;
    f->group = c->group;
    f->expected_votes = c->expected;
    f->recnxinterval = c->recnx;
    f->timvcfail = c->timvcfail;
    f->cfg_version = c->version;
    for (k = 1; k <= FARM_MAXNODE; k++) {
        farm_node *n = &f->node[k];
        if (!c->node[k].id) {
            if (n->id && k != f->self) {
                if (f->net) vrt$$net_retire(f, k);
                vrt$$fill(n, 0, sizeof *n);
            }
            continue;
        }
        if (n->id && !vrt$$streq(n->name, c->node[k].name)) {
            if (f->net && k != f->self) vrt$$net_retire(f, k);
            vrt$$fill(n, 0, sizeof *n);
        }
        n->id = k;
        n->votes = c->node[k].votes;
        vrt$$move(n->name, c->node[k].name, sizeof n->name);
        vrt$$move(n->addr, c->node[k].addr, sizeof n->addr);
    }
}

/*
* Function: apply_text
*
* Description: Takes the configuration text t (n bytes) over into f if it is
*              newer than f's and valid, and hands it to the program to keep
*              (f->m held). 1 if it was taken.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       t          char *       const           IN
*       n          size_t       -               IN
*
* Side effects: Through cfg_apply, vrt$$lock_post_text, vrt$$zalloc,
*               vrt$$zfree: changes g_default_once, g_reg and t_zstatus; writes
*               files, pipes or devices; sends on the network; signals events
*               or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static int apply_text(vrt$$farm *f, const char *t, size_t n)
{
    farm_cfg *c = (farm_cfg *) vrt$$zalloc(f->zone, sizeof *c);
    int took = 0;
    if (!c) return 0;
    if (VRT$OK(cfg_parse(t, n, c)) && c->version > f->cfg_version && c->group == f->group &&
        c->node[f->self].id && vrt$$streq(c->node[f->self].name, f->node[f->self].name)) {
        cfg_apply(f, c);
        vrt$$lock_post_text(f, EV_SAVE, t, n);
        took = 1;
    }
    vrt$$zfree(f->zone, c, sizeof *c);
    return took;
}

/* ---- votes, quorum, the directory ------------------------------------- */

/*
* Function: vrt$$farm_votes
*
* Description: The votes of the nodes in s.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       s          farm_set     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$farm_votes(const vrt$$farm *f, farm_set s)
{
    unsigned int k, v = 0;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if ((s & FARM_BIT(k)) && f->node[k].id) v += f->node[k].votes;
    return v;
}

/*
* Function: vrt$$farm_voters
*
* Description: The nodes of the configuration that have a vote.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
farm_set vrt$$farm_voters(const vrt$$farm *f)
{
    farm_set s = 0;
    unsigned int k;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->node[k].id && f->node[k].votes) s |= FARM_BIT(k);
    return s;
}

/*
* Function: quorum_of
*
* Description: QUORUM for the members s: (the higher of EXPECTED_VOTES and the
*              votes of s, + 2) / 2, rounded down - VMS's (VOTES + 2) / 2 of
*              the running cluster, never below its estimate (EXPECTED_VOTES +
*              2) / 2 at the start (vrt_farm.h).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       s          farm_set     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-20  Bruli       Claude       Described as VMS has it: (VOTES + 2) / 2 running, the estimate at the start
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int quorum_of(const vrt$$farm *f, farm_set s)
{
    unsigned int e = f->expected_votes, v = vrt$$farm_votes(f, s);
    if (v > e) e = v;
    return (e + 2) / 2;
}

/*
* Function: vrt$$farm_quorum
*
* Description: QUORUM of the farm with its present members.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$farm_quorum(const vrt$$farm *f)
{
    return quorum_of(f, f->members);
}

/*
* Function: vrt$$farm_timvcfail_ms
*
* Description: TIMVCFAIL in milliseconds (the parameter is in 1/100 s).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t vrt$$farm_timvcfail_ms(const vrt$$farm *f)
{
    return (uint64_t) f->timvcfail * 10u;
}

/*
* Function: vrt$$farm_recnx_ms
*
* Description: RECNXINTERVAL in milliseconds (the parameter is in seconds).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
uint64_t vrt$$farm_recnx_ms(const vrt$$farm *f)
{
    return (uint64_t) f->recnxinterval * 1000u;
}

/*
* Function: fnv64
*
* Description: FNV-1a 64 of n bytes at p: which member holds the directory
*              entry of a resource. Not a security hash: an attacker who could
*              choose resource names would only move them between directory
*              nodes.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       p          unsigned char *  const           IN
*       n          unsigned int     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static uint64_t fnv64(const unsigned char *p, unsigned int n)
{
    uint64_t h = 1469598103934665603ULL;
    unsigned int i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/*
* Function: vrt$$farm_dirnode
*
* Description: The member that holds the directory entry of the resource name
*              (nlen bytes): the directory is spread over the members of the
*              present transition in the order of their ids, every member with
*              the same share (LOCKDIRWT 1 on every node). 0 without members.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      const           IN
*       name       unsigned char *  const           IN
*       nlen       unsigned int     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$farm_dirnode(const vrt$$farm *f, const unsigned char *name, unsigned int nlen)
{
    unsigned int k, count = 0, pick;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->members & FARM_BIT(k)) count++;
    if (!count) return 0;
    pick = (unsigned int) (fnv64(name, nlen) % count);
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->members & FARM_BIT(k)) {
            if (pick == 0) return k;
            pick--;
        }
    return 0;
}

/* ---- console messages and states -------------------------------------- */

/*
* Function: console
*
* Description: A console message of this node, "%CNXMAN, <text>" with the name
*              of a node where one is given: to the program's message routine
*              through the dispatch thread (f->m held).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       text       char *       const           IN
*       node       char *       const           IN
*
* Side effects: Through vrt$$lock_post_text: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; signals events or
*               other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-28  Bruli       Claude       The message put together in a line of VMSRT's own, not by snprintf
*
* Copyright: (C) Bruli, 2026
*
*/
static void console(vrt$$farm *f, const char *text, const char *node)
{
    /* a message is at most 159 bytes, as it was in the buffer snprintf
     * wrote it to: what is longer is cut there */
    enum { MSG_MAX = 159 };
    vrt$$line l;
    l.n = 0;
    vrt$$line_text(&l, "%CNXMAN, ");
    vrt$$line_text(&l, text);
    if (node) vrt$$line_text(&l, node);
    vrt$$lock_post_text(f, EV_MSG, l.b, l.n < MSG_MAX ? l.n : MSG_MAX);
}

/*
* Function: vrt$$farm_set_state
*
* Description: Changes this node's state (f->m held) and tells the program
*              (VRT$FARM_WATCH) and the waiting callers of the farm.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       state      int          -               IN
*
* Side effects: Through vrt$$cond_broadcast, vrt$$lock_post_watch: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_set_state(vrt$$farm *f, int state)
{
    if (f->state == state) return;
    f->state = state;
    vrt$$lock_post_watch(f);
    vrt$$cond_broadcast(&f->cv);
}

/* ---- circuits and hellos ----------------------------------------------- */

/*
* Function: reach_self
*
* Description: The nodes this node has a working circuit to - something heard
*              on it within TIMVCFAIL - and itself.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       now        uint64_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_set reach_self(const vrt$$farm *f, uint64_t now)
{
    farm_set r = FARM_BIT(f->self);
    uint64_t t = vrt$$farm_timvcfail_ms(f);
    unsigned int k;
    for (k = 1; k <= FARM_MAXNODE; k++) {
        const farm_node *n = &f->node[k];
        if (k != f->self && n->id && n->link && now - n->last_rx < t) r |= FARM_BIT(k);
    }
    return r;
}

/*
* Function: vrt$$farm_vc_up
*
* Description: The circuit to node id is up (farm_net.c, after the handshake;
*              f->m held). A node that comes back with another incarnation than
*              at the last transition has restarted: its locks are gone, and a
*              transition must say so to every node.
*
* Parameters:
*
*       Parameter    Datatype      const/volatile  Input/Output/Both
*       f            vrt$$farm *   -               IN/OUT
*       id           unsigned int  -               IN
*       incarnation  uint64_t      -               IN
*
* Side effects: Through console: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_vc_up(vrt$$farm *f, unsigned int id, uint64_t incarnation)
{
    farm_node *n = &f->node[id];
    n->last_rx = vrt$$mono_ms();
    n->vc_lost_at = 0;
    if (n->incarnation && n->incarnation != incarnation) f->dirty = 1;
    n->incarnation = incarnation;
    if (f->members & FARM_BIT(id)) f->dirty = 1;     /* messages may be lost */
    console(f, "Established connection to system ", n->name);
}

/*
* Function: vrt$$farm_vc_down
*
* Description: The circuit to node id broke (f->m held): from now on its
*              RECNXINTERVAL runs; a member of the present transition is
*              removed only when it has not come back by then.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       id         unsigned int  -               IN
*
* Side effects: Through console: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_vc_down(vrt$$farm *f, unsigned int id)
{
    farm_node *n = &f->node[id];
    if (!n->vc_lost_at) n->vc_lost_at = vrt$$mono_ms();
    n->hello_confirms = 0;
    if (f->members & FARM_BIT(id)) {
        f->dirty = 1;
        console(f, "Lost connection to system ", n->name);
    }
}

/*
* Function: send_hello
*
* Description: A hello to node to (f->m held): this node's transition and its
*              members, whether it confirms them (a member that has not
*              accepted a newer transition), the nodes it reaches, the version
*              of its configuration and its incarnation.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       to         unsigned int  -               IN
*       now        uint64_t      -               IN
*
* Side effects: Through vrt$$net_send: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void send_hello(vrt$$farm *f, unsigned int to, uint64_t now)
{
    unsigned char m[64];
    farm_buf b = { m, 0, sizeof m, 0 };
    int confirms = (f->members & FARM_BIT(f->self)) && f->accepted == f->tn &&
                   (f->state == F_RUNNING || f->state == F_REBUILD || f->state == F_HUNG);
    vrt$$fb_u8(&b, M_HELLO);
    vrt$$fb_u64(&b, f->tn);
    vrt$$fb_u64(&b, f->members);
    vrt$$fb_u64(&b, reach_self(f, now));
    vrt$$fb_u32(&b, f->cfg_version);
    vrt$$fb_u8(&b, (unsigned int) confirms);
    vrt$$fb_u64(&b, f->incarnation);
    if (!b.bad) vrt$$net_send(f, to, m, b.n);
}

/*
* Function: cluexit
*
* Description: This node was removed from the farm while it could not hear it,
*              and now hears that the farm went on without it: as a VMS node
*              does with the bugcheck CLUEXIT, it stops. Its locks were
*              released by the others long ago; to go on would be to act on
*              them. f->m held; released on the way out. The console message
*              goes to the program synchronously - the process ends right
*              after. A test sets f->cluexit to see it instead.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               OUT
*
* Side effects: Ends the process.
*               Starts, ends or controls processes and jobs (TerminateProcess,
*               _exit).
*               Calls f->cluexit and f->msg, which the caller passed: what they
*               do is the caller's.
*               Through vrt$$line_write: writes files, pipes or devices.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-28  Bruli       Claude       The last line by vrt$$line_write, not by fprintf and fflush
*
* Copyright: (C) Bruli, 2026
*
*/
static void cluexit(vrt$$farm *f)
{
    static const char text[] = "%CNXMAN, Removed from the farm, CLUEXIT";
    f->state = F_STOPPED;
    if (f->cluexit) {
        f->cluexit(f);
        return;
    }
    /* the process ends here: the message routine runs without the node's
     * lock, which it might want (VRT$FARM_SHOW) */
    vrt$$mutex_unlock(&f->m);
    if (f->msg) {
        struct dsc$descriptor d;
        d.dsc$w_length = (unsigned short) (sizeof text - 1);
        d.dsc$b_dtype = DSC$K_DTYPE_T;
        d.dsc$b_class = DSC$K_CLASS_S;
        d.dsc$a_pointer = (char *) text;
        f->msg(&d, f->prm);
    }
    {
        /* to the standard error stream by the system's write: there is no
         * stream of the C library to flush before the process ends */
        vrt$$line l;
        l.n = 0;
        vrt$$line_text(&l, text);
        vrt$$line_write(&l, 2);
    }
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), SS$_ABORT);
#else
    _exit(1);
#endif
}

/*
* Function: on_hello
*
* Description: A hello of node from (f->m held): what it reaches, its
*              transition and members, its configuration's version (an older
*              one gets ours, a newer one is asked for). Its hello shows that
*              the farm went on without this node, which was a member: CLUEXIT.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through cluexit, vrt$$net_send: changes g_default_once, g_reg
*               and t_zstatus; writes files, pipes or devices; starts, ends or
*               controls processes and jobs; sends on the network; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_hello(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    farm_node *n = &f->node[from];
    uint64_t tn = vrt$$fg_u64(b), inc;
    farm_set members = vrt$$fg_u64(b), reach = vrt$$fg_u64(b);
    unsigned int cfgv = vrt$$fg_u32(b), confirms = vrt$$fg_u8(b);
    inc = vrt$$fg_u64(b);
    if (b->bad) return;
    n->hello_tn = tn;
    n->hello_members = members;
    n->reach = reach;
    n->hello_cfg = cfgv;
    n->hello_confirms = (int) confirms;
    n->hello_at = vrt$$mono_ms();
    if (n->incarnation != inc) {
        n->incarnation = inc;
        f->dirty = 1;
    }
    if (confirms && tn > f->tn && !(members & FARM_BIT(f->self)) && (f->members & FARM_BIT(f->self))) {
        cluexit(f);
        return;
    }
    if (cfgv > f->cfg_version) {
        unsigned char m[2] = { M_CFG, 0 };                 /* send me yours */
        vrt$$net_send(f, from, m, sizeof m);
    }
}

/* ---- state transitions ----------------------------------------------------- */

/*
* Function: clique
*
* Description: The members a transition proposed by this node would have: this
*              node, and every node of the configuration it has a working
*              circuit to that sees this node and every node already taken -
*              each by the other's hello as well - taken in the order of their
*              ids. VMS requires every member to reach every other; so does
*              this.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       now        uint64_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_set clique(const vrt$$farm *f, uint64_t now)
{
    farm_set r = reach_self(f, now), c = FARM_BIT(f->self);
    unsigned int x, y;
    for (x = 1; x <= FARM_MAXNODE; x++) {
        int ok = 1;
        if (x == f->self || !f->node[x].id || !(r & FARM_BIT(x)) || !(f->node[x].reach & FARM_BIT(f->self)))
            continue;
        for (y = 1; y <= FARM_MAXNODE && ok; y++)
            if (y != f->self && (c & FARM_BIT(y)) &&
                (!(f->node[x].reach & FARM_BIT(y)) || !(f->node[y].reach & FARM_BIT(x))))
                ok = 0;
        if (ok) c |= FARM_BIT(x);
    }
    return c;
}

/*
* Function: lowest
*
* Description: The lowest node id in s (0 for the empty set): the coordinator
*              of a transition with the members s.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          farm_set  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int lowest(farm_set s)
{
    unsigned int k;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (s & FARM_BIT(k)) return k;
    return 0;
}

/*
* Function: send_proposal
*
* Description: The proposal (or commit) of the transition f->c_tn to node to
*              (f->m held): the nodes that must accept it, its members, the
*              version of the configuration it starts from, and the
*              configuration change it carries, if any.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       to         unsigned int  -               IN
*       type       unsigned int  -               IN
*
* Side effects: Through vrt$$net_send, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void send_proposal(vrt$$farm *f, unsigned int to, unsigned int type)
{
    unsigned char *m;
    size_t cap = 64 + FARM_CFGMAX;
    farm_buf b;
    m = (unsigned char *) vrt$$zalloc(f->zone, cap);
    if (!m) return;
    b.p = m;
    b.n = 0;
    b.cap = cap;
    b.bad = 0;
    vrt$$fb_u8(&b, type);
    vrt$$fb_u64(&b, f->c_tn);
    vrt$$fb_u64(&b, f->c_members);
    vrt$$fb_u64(&b, f->c_keep);
    vrt$$fb_u32(&b, f->cfg_version);
    vrt$$fb_u32(&b, f->c_with_cfg ? f->c_cfg_version : 0);
    vrt$$fb_str(&b, f->c_cfg, f->c_with_cfg ? f->c_cfg_len : 0);
    if (!b.bad) vrt$$net_send(f, to, m, b.n);
    vrt$$zfree(f->zone, m, cap);
}

/*
* Function: accept_local
*
* Description: This node accepts the transition tn - accepted by the nodes s,
*              with the members keep and the configuration cfg (version cfgv,
*              or none) - (f->m held): no higher one may be accepted after it,
*              and lock activity stops until it is committed.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       tn         uint64_t      -               IN
*       s          farm_set      -               IN
*       keep       farm_set      -               IN
*       cfg        char *        const           IN
*       clen       size_t        -               IN
*       cfgv       unsigned int  -               IN
*       now        uint64_t      -               IN
*
* Side effects: Through vrt$$farm_set_state, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void accept_local(vrt$$farm *f, uint64_t tn, farm_set s, farm_set keep, const char *cfg, size_t clen,
                         unsigned int cfgv, uint64_t now)
{
    if (f->acc_cfg) {
        vrt$$zfree(f->zone, f->acc_cfg, f->acc_cfg_len + 1);
        f->acc_cfg = NULL;
    }
    if (cfg && clen && cfgv > f->cfg_version) {
        f->acc_cfg = (char *) vrt$$zalloc(f->zone, clen + 1);
        if (f->acc_cfg) {
            vrt$$move(f->acc_cfg, cfg, clen);
            f->acc_cfg_len = clen;
            f->acc_cfg_version = cfgv;
        }
    }
    f->accepted = tn;
    f->acc_members = s;
    f->acc_keep = keep;
    f->accepted_at = now;
    vrt$$farm_set_state(f, F_TRANSITION);
}

/*
* Function: left_farm
*
* Description: This node accepted a transition whose configuration no longer
*              has it, and it is committed: it was removed from the farm in
*              order (f->m held). It tells the program to forget the farm (the
*              save routine with an empty configuration), answers the requests
*              it holds - its own removal done, the others to be asked
*              elsewhere -, releases its locks and stops (F_STOPPED). Its
*              circuits stay until the program stops the node; the others
*              closed theirs when they took the new configuration.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through console, join_answer, vrt$$farm_set_state,
*               vrt$$lock_drop_all, vrt$$lock_post_text, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; signals events or other threads;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void left_farm(vrt$$farm *f)
{
    const char *me = f->node[f->self].name;
    console(f, "Removed from the farm system ", me);
    while (f->joins) {
        farm_joinreq *j = (farm_joinreq *) f->joins;
        f->joins = j->next;
        join_answer(f, j->jl, j->leave && vrt$$streq(j->name, me) ? SS$_NORMAL : SS$_NOSUCHNODE, 0);
        vrt$$zfree(f->zone, j, sizeof *j);
    }
    if (f->acc_cfg) {
        vrt$$zfree(f->zone, f->acc_cfg, f->acc_cfg_len + 1);
        f->acc_cfg = NULL;
    }
    if (f->c_cfg) {
        vrt$$zfree(f->zone, f->c_cfg, FARM_CFGMAX + 1);
        f->c_cfg = NULL;
    }
    f->c_tn = 0;
    f->tn = f->accepted;
    f->members = f->acc_keep;
    f->departed = 0;
    vrt$$lock_post_text(f, EV_SAVE, "", 0);
    vrt$$farm_set_state(f, F_STOPPED);
    vrt$$lock_drop_all(f);
}

/*
* Function: vrt$$farm_commit_local
*
* Description: Commits the accepted transition on this node (f->m held): its
*              configuration, if it brings one, its members, which nodes
*              departed (left, or restarted - their locks are gone), how long
*              nothing may be granted (a departed node that did not accept the
*              transition and whose circuit was still up must have seen its
*              quorum go first), and the start of the lock database's rebuild.
*              A transition whose configuration no longer has this node:
*              left_farm.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through apply_text, console, left_farm, vrt$$farm_set_state,
*               vrt$$lock_commit, vrt$$zfree: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_commit_local(vrt$$farm *f)
{
    farm_set old = f->members, removed, departed;
    uint64_t now = vrt$$mono_ms(), tv = vrt$$farm_timvcfail_ms(f);
    unsigned int k;
    char names[FARM_MAXNODE * (FARM_NAMELEN + 1) + 1];
    size_t nn = 0;
    char gone[FARM_MAXNODE + 1][FARM_NAMELEN + 1];
    if (!(f->acc_keep & FARM_BIT(f->self))) {
        left_farm(f);
        return;
    }
    /* the names of the members that go, before a new configuration may
     * forget them */
    for (k = 1; k <= FARM_MAXNODE; k++) vrt$$move(gone[k], f->node[k].name, FARM_NAMELEN + 1);
    if (f->acc_cfg) {
        apply_text(f, f->acc_cfg, f->acc_cfg_len);
        vrt$$zfree(f->zone, f->acc_cfg, f->acc_cfg_len + 1);
        f->acc_cfg = NULL;
    }
    if (f->c_cfg && f->c_cfg_version <= f->cfg_version) {
        vrt$$zfree(f->zone, f->c_cfg, FARM_CFGMAX + 1);
        f->c_cfg = NULL;
    }
    removed = old & ~f->acc_keep;
    departed = removed;
    f->hold_until = 0;
    for (k = 1; k <= FARM_MAXNODE; k++) {
        farm_node *n = &f->node[k];
        if (k == f->self) continue;
        if ((old & f->acc_keep & FARM_BIT(k)) && n->inc_at_tn && n->inc_at_tn != n->incarnation)
            departed |= FARM_BIT(k);
        /* a removed node that accepted this transition knows it is out; one
         * that did not may still think it is in - until its circuits fail */
        if ((removed & ~f->acc_members & FARM_BIT(k)) &&
            (n->link || (n->vc_lost_at && now - n->vc_lost_at < tv)) && f->accepted_at + tv > f->hold_until)
            f->hold_until = f->accepted_at + tv;
    }
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->acc_keep & FARM_BIT(k)) {
            size_t l = vrt$$strlen(f->node[k].name);
            f->node[k].inc_at_tn = f->node[k].incarnation;
            if (nn + l + 2 < sizeof names) {
                if (nn) names[nn++] = ' ';
                vrt$$move(names + nn, f->node[k].name, l);
                nn += l;
            }
        }
    names[nn] = 0;
    if (!(f->members & FARM_BIT(f->self))) console(f, "Now a farm member -- system ", f->node[f->self].name);
    f->tn = f->accepted;
    f->members = f->acc_keep;
    f->departed = departed;
    f->dirty = 0;
    if (f->c_tn && f->c_tn <= f->tn) f->c_tn = 0;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if ((removed & FARM_BIT(k)) && gone[k][0]) console(f, "Removed from the farm system ", gone[k]);
    console(f, "Completing farm state transition, members: ", names);
    vrt$$farm_set_state(f, F_REBUILD);
    vrt$$lock_commit(f, old);
}

/*
* Function: keep_under
*
* Description: The members a transition accepted by the nodes s would have with
*              the configuration change t (n bytes): the nodes of s that are in
*              it. 0 if t is not a valid change of f's configuration - the next
*              version, of the same farm - or if those members have no quorum
*              under it. With the quorum of s under the configuration f has
*              now, checked by the caller, no part of the farm can have quorum
*              at the same time under either configuration.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       s          farm_set     -               IN
*       t          char *       const           IN
*       n          size_t       -               IN
*
* Side effects: Through vrt$$zalloc, vrt$$zfree: changes g_default_once, g_reg
*               and t_zstatus; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static farm_set keep_under(const vrt$$farm *f, farm_set s, const char *t, size_t n)
{
    farm_cfg *c = (farm_cfg *) vrt$$zalloc(f->zone, sizeof *c);
    farm_set keep = 0;
    if (!c) return 0;
    if (VRT$OK(cfg_parse(t, n, c)) && c->version == f->cfg_version + 1 && c->group == f->group) {
        keep = s & cfg_nodes(c);
        if (cfg_votes(c, keep) < cfg_quorum(c, keep)) keep = 0;
    }
    vrt$$zfree(f->zone, c, sizeof *c);
    return keep;
}

/*
* Function: coordinate
*
* Description: The coordinator's part of a transition (f->m held): when this
*              node is the lowest of the nodes that reach each other, the
*              membership must change - a node came or is gone for longer than
*              RECNXINTERVAL, a member's circuit broke, a member restarted, a
*              configuration change waits - and those nodes have quorum, it
*              proposes the next transition, with the configuration change if
*              its members have quorum under it too (otherwise the change
*              waits, and the transition goes ahead without it); when all have
*              accepted, it commits; a proposal not accepted in time is given
*              up and made anew with what is known then. A change nobody asks
*              for any more is given up after FARM_JOIN_MS / 2.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       now        uint64_t     -               IN
*
* Side effects: Through accept_local, console, keep_under, send_proposal,
*               vrt$$farm_commit_local, vrt$$zfree: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; signals events or other threads; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void coordinate(vrt$$farm *f, uint64_t now)
{
    farm_set c, gone, keep;
    unsigned int k;
    uint64_t rx = vrt$$farm_recnx_ms(f), tn;
    if (f->c_tn) {
        if (f->accepted != f->c_tn) {
            f->c_tn = 0;                       /* this node accepted another */
        } else if (f->c_acks == f->c_members) {
            for (k = 1; k <= FARM_MAXNODE; k++)
                if (k != f->self && f->node[k].id && f->node[k].link) send_proposal(f, k, M_COMMIT);
            f->c_tn = 0;
            vrt$$farm_commit_local(f);
        } else if (now > f->c_deadline) {
            f->c_tn = 0;
        }
        return;
    }
    /* a change made for a configuration that moved on since, or that
     * nobody waits for any more, is given up; join_tick makes it anew */
    if (f->c_cfg && (f->c_cfg_version != f->cfg_version + 1 || now > f->c_cfg_until)) {
        vrt$$zfree(f->zone, f->c_cfg, FARM_CFGMAX + 1);
        f->c_cfg = NULL;
    }
    c = clique(f, now);
    if (lowest(c) != f->self) return;
    /* a member that is not in the clique: removed only once it has been
     * away for RECNXINTERVAL - it may come back, as on VMS */
    gone = f->members & ~c;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if ((gone & FARM_BIT(k)) && !(f->node[k].vc_lost_at && now - f->node[k].vc_lost_at >= rx)) return;
    if (vrt$$farm_votes(f, c) < quorum_of(f, c)) return;
    keep = f->c_cfg ? keep_under(f, c, f->c_cfg, f->c_cfg_len) : 0;
    f->c_with_cfg = keep != 0;
    if (!keep) keep = c;
    if (c == f->members && !f->dirty && !f->c_with_cfg && f->state != F_FORMING) return;
    if (f->accepted > f->tn && now - f->accepted_at < FARM_PROPOSE_MS) return;   /* someone else's */
    tn = f->accepted > f->tn ? f->accepted : f->tn;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->node[k].hello_tn > tn) tn = f->node[k].hello_tn;
    f->c_tn = tn + 1;
    f->c_members = c;
    f->c_keep = keep;
    f->c_acks = FARM_BIT(f->self);
    f->c_deadline = now + FARM_PROPOSE_MS;
    if (f->state == F_RUNNING || f->state == F_HUNG || f->state == F_REBUILD)
        console(f, "Proposing reconfiguration of the farm", NULL);
    accept_local(f, f->c_tn, c, keep, f->c_with_cfg ? f->c_cfg : NULL, f->c_with_cfg ? f->c_cfg_len : 0,
                 f->c_with_cfg ? f->c_cfg_version : 0, now);
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (k != f->self && (c & FARM_BIT(k))) send_proposal(f, k, M_PROPOSE);
}

/*
* Function: on_proposal
*
* Description: A proposal from node from (f->m held): accepted only if it is
*              newer than every transition this node accepted, this node is one
*              of the nodes to accept it, the proposer is their lowest, this
*              node reaches every one of them, they have quorum, the proposal
*              starts from this node's configuration, and a configuration
*              change it carries is valid with its members having quorum under
*              it (keep_under); a proposer that is not a member must not leave
*              out a member this node reaches. The answer: M_ACCEPT, or M_NAK -
*              a node whose configuration is behind gets the new one through
*              the hellos, and the coordinator tries again.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through accept_local, keep_under, vrt$$net_send, vrt$$zalloc,
*               vrt$$zfree: changes g_default_once, g_reg and t_zstatus; writes
*               files, pipes or devices; sends on the network; signals events
*               or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_proposal(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    uint64_t tn = vrt$$fg_u64(b), now = vrt$$mono_ms();
    farm_set s = vrt$$fg_u64(b), keep = vrt$$fg_u64(b);
    unsigned int base = vrt$$fg_u32(b), cfgv = vrt$$fg_u32(b);
    char *cfg = (char *) vrt$$zalloc(f->zone, FARM_CFGMAX);
    size_t clen = cfg ? vrt$$fg_str(b, cfg, FARM_CFGMAX) : 0;
    unsigned char m[16];
    farm_buf r = { m, 0, sizeof m, 0 };
    int ok = cfg && !b->bad && tn > f->accepted && (s & FARM_BIT(f->self)) && lowest(s) == from &&
             (s & ~reach_self(f, now)) == 0 && vrt$$farm_votes(f, s) >= quorum_of(f, s) &&
             base == f->cfg_version;
    /* a proposer that is not a member may not take the farm away from a
     * member this node still reaches: a node that comes back and cannot
     * reach every member (yet) waits outside, as on VMS - it does not
     * split the farm it wants to join */
    if (ok && (f->members & FARM_BIT(f->self)) && !(f->members & FARM_BIT(from)) &&
        (f->members & reach_self(f, now) & ~s))
        ok = 0;
    if (ok) ok = clen ? cfgv == f->cfg_version + 1 && keep && keep == keep_under(f, s, cfg, clen) : keep == s;
    if (ok) accept_local(f, tn, s, keep, clen ? cfg : NULL, clen, cfgv, now);
    vrt$$fb_u8(&r, ok ? M_ACCEPT : M_NAK);
    vrt$$fb_u64(&r, tn);
    vrt$$net_send(f, from, m, r.n);
    if (cfg) vrt$$zfree(f->zone, cfg, FARM_CFGMAX);
}

/*
* Function: on_commit
*
* Description: A commit from the coordinator from (f->m held). The transition
*              this node accepted: committed here too. One that leaves this
*              node out while it is a member, without this node having accepted
*              it: CLUEXIT. Otherwise only its configuration matters (a node
*              that is not a member learns of a join).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through apply_text, cluexit, vrt$$farm_commit_local,
*               vrt$$zalloc, vrt$$zfree: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; starts, ends or
*               controls processes and jobs; sends on the network; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_commit(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    uint64_t tn = vrt$$fg_u64(b);
    farm_set s = vrt$$fg_u64(b), keep = vrt$$fg_u64(b);
    unsigned int base = vrt$$fg_u32(b), cfgv = vrt$$fg_u32(b);
    char *cfg = (char *) vrt$$zalloc(f->zone, FARM_CFGMAX);
    size_t clen = cfg ? vrt$$fg_str(b, cfg, FARM_CFGMAX) : 0;
    (void) base;
    if (!cfg || b->bad) {
        if (cfg) vrt$$zfree(f->zone, cfg, FARM_CFGMAX);
        return;
    }
    if (tn == f->accepted && s == f->acc_members && keep == f->acc_keep && lowest(s) == from && tn > f->tn) {
        vrt$$farm_commit_local(f);
    } else if (tn > f->tn && !(keep & FARM_BIT(f->self))) {
        if (f->members & FARM_BIT(f->self)) {
            vrt$$zfree(f->zone, cfg, FARM_CFGMAX);
            cluexit(f);
            return;
        }
        if (clen && cfgv > f->cfg_version) apply_text(f, cfg, clen);
    }
    vrt$$zfree(f->zone, cfg, FARM_CFGMAX);
}

/* ---- joining --------------------------------------------------------- */


/*
* Function: find_name
*
* Description: The id of the node called name in f's configuration, 0 if there
*              is none.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       name       char *       const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int find_name(const vrt$$farm *f, const char *name)
{
    unsigned int k;
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->node[k].id && vrt$$streq(f->node[k].name, name)) return k;
    return 0;
}

/*
* Function: join_reply
*
* Description: Answers the program on circuit jl (f->m held): the status, a
*              node's id and a text - the farm's configuration, or its view
*              (M_SHOW) (M_JOINED).
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       jl         void *        -               IN/OUT
*       status     unsigned int  -               IN
*       id         unsigned int  -               IN
*       text       char *        const           IN
*       n          size_t        -               IN
*
* Side effects: Through vrt$$net_join_reply, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void join_reply(vrt$$farm *f, void *jl, unsigned int status, unsigned int id, const char *text, size_t n)
{
    size_t cap = 32 + n;
    unsigned char *m = (unsigned char *) vrt$$zalloc(f->zone, cap);
    farm_buf b;
    if (!m) return;
    b.p = m;
    b.n = 0;
    b.cap = cap;
    b.bad = 0;
    vrt$$fb_u8(&b, M_JOINED);
    vrt$$fb_u32(&b, status);
    vrt$$fb_u32(&b, id);
    vrt$$fb_str(&b, text, n);
    if (!b.bad) vrt$$net_join_reply(f, jl, m, b.n);
    vrt$$zfree(f->zone, m, cap);
}

/*
* Function: join_answer
*
* Description: Answers the node joining (or the program asking to remove one)
*              on circuit jl (f->m held): the status, its id and, on success,
*              the farm's configuration.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       jl         void *        -               IN/OUT
*       status     unsigned int  -               IN
*       id         unsigned int  -               IN
*
* Side effects: Through join_reply, vrt$$farm_cfg_text, vrt$$zalloc,
*               vrt$$zfree: changes g_default_once, g_reg and t_zstatus; writes
*               files, pipes or devices; sends on the network; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void join_answer(vrt$$farm *f, void *jl, unsigned int status, unsigned int id)
{
    char *cfg = (char *) vrt$$zalloc(f->zone, FARM_CFGMAX);
    size_t clen = 0;
    if (!cfg) return;
    if (VRT$OK(status)) clen = vrt$$farm_cfg_text(f, cfg, FARM_CFGMAX);
    join_reply(f, jl, status, id, cfg, clen);
    vrt$$zfree(f->zone, cfg, FARM_CFGMAX);
}

/*
* Function: join_check
*
* Description: Whether a node called name, at addr, can be added to f's
*              configuration: SS$_NORMAL; SS$_DUPLNAM if another node has the
*              name (the same node again - same name and address - is no error:
*              *existing is its id), SS$_EXENQLM if the farm has 63 nodes
*              already. Its votes are the farm's to give (cfg_balance).
*
* Parameters:
*
*       Parameter  Datatype        const/volatile  Input/Output/Both
*       f          vrt$$farm *     const           IN
*       name       char *          const           IN
*       addr       char *          const           IN
*       existing   unsigned int *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int join_check(const vrt$$farm *f, const char *name, const char *addr, unsigned int *existing)
{
    unsigned int k = find_name(f, name), used = 0;
    *existing = 0;
    if (k) {
        if (!vrt$$streq(f->node[k].addr, addr)) return SS$_DUPLNAM;
        *existing = k;
        return SS$_NORMAL;
    }
    for (k = 1; k <= FARM_MAXNODE; k++)
        if (f->node[k].id) used++;
    if (used >= FARM_MAXNODE) return SS$_EXENQLM;
    return SS$_NORMAL;
}

/*
* Function: cfg_change_set
*
* Description: The coordinator's configuration change, to be proposed with the
*              next transition (f->m held): c with its votes balanced and the
*              version after f's. Nothing if it does not fit.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       c          farm_cfg *   -               IN/OUT
*
* Side effects: Through vrt$$zalloc, vrt$$zfree: changes g_default_once, g_reg
*               and t_zstatus; writes files, pipes or devices; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cfg_change_set(vrt$$farm *f, farm_cfg *c)
{
    char *t = (char *) vrt$$zalloc(f->zone, FARM_CFGMAX + 1);
    size_t n;
    if (!t) return;
    cfg_balance(c);
    c->version = f->cfg_version + 1;
    n = cfg_write(c, t, FARM_CFGMAX);
    if (!n) {
        vrt$$zfree(f->zone, t, FARM_CFGMAX + 1);
        return;
    }
    /* the block keeps its size; c_cfg_len is the text's */
    f->c_cfg = t;
    f->c_cfg_len = n;
    f->c_cfg_version = c->version;
    f->c_cfg_until = vrt$$mono_ms() + FARM_JOIN_MS / 2;
}

/*
* Function: cfg_change_add
*
* Description: The coordinator prepares the configuration with the node name
*              (addr) added under the lowest free id (f->m held). Nothing if a
*              change waits already or the node cannot be added.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       name       char *       const           IN
*       addr       char *       const           IN
*
* Side effects: Through cfg_change_set, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cfg_change_add(vrt$$farm *f, const char *name, const char *addr)
{
    farm_cfg *c;
    unsigned int k, existing;
    /* one change at a time, and none while a proposal is out: the commit
     * must carry the configuration its proposal carried */
    if (f->c_cfg || f->c_tn || !VRT$OK(join_check(f, name, addr, &existing)) || existing) return;
    c = (farm_cfg *) vrt$$zalloc(f->zone, sizeof *c);
    if (!c) return;
    cfg_of(f, c);
    for (k = 1; k <= FARM_MAXNODE && c->node[k].id; k++) {
    }
    c->node[k].id = k;
    vrt$$move(c->node[k].name, name, vrt$$strlen(name) + 1);
    vrt$$move(c->node[k].addr, addr, vrt$$strlen(addr) + 1);
    cfg_change_set(f, c);
    vrt$$zfree(f->zone, c, sizeof *c);
}

/*
* Function: cfg_change_remove
*
* Description: The coordinator prepares the configuration without the node name
*              (f->m held). Nothing if a change waits already, the node is not
*              in the farm, or it is the farm's last node (a farm of none does
*              not exist: its last node simply forgets it).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       name       char *       const           IN
*
* Side effects: Through cfg_change_set, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void cfg_change_remove(vrt$$farm *f, const char *name)
{
    farm_cfg *c;
    unsigned int k = find_name(f, name);
    if (f->c_cfg || f->c_tn || !k) return;
    c = (farm_cfg *) vrt$$zalloc(f->zone, sizeof *c);
    if (!c) return;
    cfg_of(f, c);
    if (c->nnodes > 1) {
        vrt$$fill(&c->node[k], 0, sizeof c->node[k]);
        cfg_change_set(f, c);
    }
    vrt$$zfree(f->zone, c, sizeof *c);
}

/*
* Function: vrt$$farm_join_msg
*
* Description: A program asks, on circuit jl, to add a node to the farm
*              (M_JOIN: the node's name and address), to remove one (M_LEAVE:
*              its name), or for this node's view of the farm (M_SHOW, answered
*              at once) (f->m held). Only a member with quorum takes the
*              request. A node already in the farm (M_JOIN) or no longer in it
*              (M_LEAVE) is answered at once; otherwise the request waits until
*              the coordinator has made the change (join_tick).
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       jl         void *           -               IN/OUT
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through join_answer, join_reply, vrt$$zalloc, vrt$$zfree:
*               changes g_default_once, g_reg and t_zstatus; writes files,
*               pipes or devices; sends on the network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_join_msg(vrt$$farm *f, void *jl, const unsigned char *msg, size_t len)
{
    farm_buf b = { (unsigned char *) msg, 0, len, 0 };
    char nm[FARM_NAMELEN + 2], name[FARM_NAMELEN + 1], addr[FARM_ADDRLEN + 1];
    size_t nl, al = 0;
    unsigned int type, existing = 0, st;
    farm_joinreq *j;
    type = vrt$$fg_u8(&b);
    if (type == M_SHOW) {
        /* the view of this node, whatever its state: the view of a node
         * without quorum is the one an operator needs most */
        size_t cap = 256 + (size_t) FARM_MAXNODE * 192, n;
        char *t = (char *) vrt$$zalloc(f->zone, cap);
        if (!t) return;
        n = show_text(f, t, cap);
        join_reply(f, jl, SS$_NORMAL, f->self, t, n);
        vrt$$zfree(f->zone, t, cap);
        return;
    }
    if (type != M_JOIN && type != M_LEAVE) return;
    nl = vrt$$fg_str(&b, nm, FARM_NAMELEN);
    if (type == M_JOIN) al = vrt$$fg_str(&b, addr, FARM_ADDRLEN);
    if (b.bad || b.n != len || !norm_name(nm, nl, name) || (type == M_JOIN && !addr_ok(addr, al))) {
        join_answer(f, jl, SS$_BADPARAM, 0);
        return;
    }
    addr[al] = 0;
    if (f->state != F_RUNNING) {
        join_answer(f, jl, SS$_NOSUCHNODE, 0);     /* no quorum: no change */
        return;
    }
    if (type == M_JOIN) {
        st = join_check(f, name, addr, &existing);
        if (!VRT$OK(st) || existing) {
            join_answer(f, jl, st, existing);
            return;
        }
    } else if (!find_name(f, name)) {
        join_answer(f, jl, SS$_NORMAL, 0);
        return;
    }
    j = (farm_joinreq *) vrt$$zalloc(f->zone, sizeof *j);
    if (!j) {
        join_answer(f, jl, SS$_INSFMEM, 0);
        return;
    }
    j->jl = jl;
    j->leave = type == M_LEAVE;
    vrt$$move(j->name, name, sizeof j->name);
    vrt$$move(j->addr, addr, sizeof j->addr);
    j->deadline = vrt$$mono_ms() + FARM_JOIN_MS;
    j->next = (farm_joinreq *) f->joins;
    f->joins = j;
}

/*
* Function: vrt$$farm_join_gone
*
* Description: The circuit jl of a joining node closed (f->m held): its request
*              is dropped.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       jl         void *       -               IN/OUT
*
* Side effects: Through vrt$$zfree: changes g_default_once and g_reg; writes
*               files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_join_gone(vrt$$farm *f, void *jl)
{
    farm_joinreq **pp = (farm_joinreq **) &f->joins;
    while (*pp) {
        farm_joinreq *j = *pp;
        if (j->jl == jl) {
            *pp = j->next;
            vrt$$zfree(f->zone, j, sizeof *j);
        } else {
            pp = &j->next;
        }
    }
}

/*
* Function: join_tick
*
* Description: The waiting requests (f->m held): a node that is now in the
*              configuration (M_JOIN) or no longer in it (M_LEAVE) is answered;
*              one that waited too long gets SS$_TIMEOUT; otherwise the
*              coordinator is asked again to make the change (or, on the
*              coordinator, the change is prepared).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       now        uint64_t     -               IN
*
* Side effects: Through cfg_change_add, cfg_change_remove, join_answer,
*               vrt$$net_send, vrt$$zfree: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void join_tick(vrt$$farm *f, uint64_t now)
{
    farm_joinreq **pp = (farm_joinreq **) &f->joins;
    unsigned int coord = lowest(f->members);
    while (*pp) {
        farm_joinreq *j = *pp;
        unsigned int k = find_name(f, j->name);
        int done = j->leave ? !k : k != 0;
        if (done || now > j->deadline) {
            join_answer(f, j->jl, done ? SS$_NORMAL : SS$_TIMEOUT, k);
            *pp = j->next;
            vrt$$zfree(f->zone, j, sizeof *j);
            continue;
        }
        if (coord == f->self) {
            if (j->leave) cfg_change_remove(f, j->name);
            else cfg_change_add(f, j->name, j->addr);
        } else if (coord && now >= j->next_ask) {
            unsigned char m[8 + FARM_NAMELEN + FARM_ADDRLEN];
            farm_buf b = { m, 0, sizeof m, 0 };
            vrt$$fb_u8(&b, M_CFG);
            vrt$$fb_u8(&b, j->leave ? 3 : 1);
            vrt$$fb_str(&b, j->name, vrt$$strlen(j->name));
            if (!j->leave) vrt$$fb_str(&b, j->addr, vrt$$strlen(j->addr));
            if (!b.bad) vrt$$net_send(f, coord, m, b.n);
            j->next_ask = now + 2000;
        }
        pp = &j->next;
    }
}

/*
* Function: on_cfg
*
* Description: M_CFG from node from (f->m held): 0 - it asks for this node's
*              configuration (it is behind); 1 - it asks the coordinator to add
*              a node; 2 - its configuration, newer than this node's; 3 - it
*              asks the coordinator to remove a node.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       f          vrt$$farm *   -               IN/OUT
*       from       unsigned int  -               IN
*       b          farm_buf *    -               IN/OUT
*
* Side effects: Through apply_text, cfg_change_add, cfg_change_remove,
*               vrt$$farm_cfg_text, vrt$$net_send, vrt$$zalloc and 1 more:
*               changes g_default_once, g_reg and t_zstatus; writes files,
*               pipes or devices; sends on the network; signals events or other
*               threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static void on_cfg(vrt$$farm *f, unsigned int from, farm_buf *b)
{
    unsigned int sub = vrt$$fg_u8(b);
    if (sub == 0) {
        size_t cap = 16 + FARM_CFGMAX, n;
        unsigned char *m = (unsigned char *) vrt$$zalloc(f->zone, cap);
        char *t = (char *) vrt$$zalloc(f->zone, FARM_CFGMAX);
        if (m && t && (n = vrt$$farm_cfg_text(f, t, FARM_CFGMAX)) != 0) {
            farm_buf r = { m, 0, cap, 0 };
            vrt$$fb_u8(&r, M_CFG);
            vrt$$fb_u8(&r, 2);
            vrt$$fb_str(&r, t, n);
            if (!r.bad) vrt$$net_send(f, from, m, r.n);
        }
        if (m) vrt$$zfree(f->zone, m, cap);
        if (t) vrt$$zfree(f->zone, t, FARM_CFGMAX);
    } else if (sub == 1) {
        char nm[FARM_NAMELEN + 2], name[FARM_NAMELEN + 1], addr[FARM_ADDRLEN + 1];
        size_t nl = vrt$$fg_str(b, nm, FARM_NAMELEN), al = vrt$$fg_str(b, addr, FARM_ADDRLEN);
        if (b->bad || lowest(f->members) != f->self || !norm_name(nm, nl, name) || !addr_ok(addr, al)) return;
        addr[al] = 0;
        cfg_change_add(f, name, addr);
    } else if (sub == 3) {
        char nm[FARM_NAMELEN + 2], name[FARM_NAMELEN + 1];
        size_t nl = vrt$$fg_str(b, nm, FARM_NAMELEN);
        if (b->bad || lowest(f->members) != f->self || !norm_name(nm, nl, name)) return;
        cfg_change_remove(f, name);
    } else if (sub == 2) {
        char *t = (char *) vrt$$zalloc(f->zone, FARM_CFGMAX);
        size_t n = t ? vrt$$fg_str(b, t, FARM_CFGMAX) : 0;
        if (t && !b->bad && n) apply_text(f, t, n);
        if (t) vrt$$zfree(f->zone, t, FARM_CFGMAX);
    }
}

/* ---- what arrives, what the clock does ---------------------------------- */

/*
* Function: vrt$$farm_recv
*
* Description: A message from member node from (f->m held): the connection
*              manager's own, or the lock manager's.
*
* Parameters:
*
*       Parameter  Datatype         const/volatile  Input/Output/Both
*       f          vrt$$farm *      -               IN/OUT
*       from       unsigned int     -               IN
*       msg        unsigned char *  const           IN
*       len        size_t           -               IN
*
* Side effects: Through on_cfg, on_commit, on_hello, on_proposal,
*               vrt$$lock_recv: changes g_default_once, g_reg and t_zstatus;
*               writes files, pipes or devices; starts, ends or controls
*               processes and jobs; sends on the network; signals events or
*               other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_recv(vrt$$farm *f, unsigned int from, const unsigned char *msg, size_t len)
{
    farm_buf b = { (unsigned char *) msg, 0, len, 0 };
    unsigned int type;
    if (!len || from == 0 || from > FARM_MAXNODE || !f->node[from].id || f->state == F_STOPPED) return;
    f->node[from].last_rx = vrt$$mono_ms();
    type = vrt$$fg_u8(&b);
    switch (type) {
    case M_HELLO:
        on_hello(f, from, &b);
        break;
    case M_PROPOSE:
        on_proposal(f, from, &b);
        break;
    case M_ACCEPT:
    case M_NAK: {
        uint64_t tn = vrt$$fg_u64(&b);
        if (!b.bad && f->c_tn && tn == f->c_tn) {
            if (type == M_ACCEPT) f->c_acks |= FARM_BIT(from);
            else f->c_tn = 0;                  /* try again with what is known */
        }
        break;
    }
    case M_COMMIT:
        on_commit(f, from, &b);
        break;
    case M_CFG:
        on_cfg(f, from, &b);
        break;
    default:
        if (type >= M_DIRLOOKUP) vrt$$lock_recv(f, from, msg, len);
        break;
    }
}

/*
* Function: votes_heard
*
* Description: The votes this node can count on now: its own, and those of the
*              members whose hello within TIMVCFAIL confirmed this very
*              transition with this node in it.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  const           IN
*       now        uint64_t     -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int votes_heard(const vrt$$farm *f, uint64_t now)
{
    unsigned int k, v = f->node[f->self].votes;
    uint64_t t = vrt$$farm_timvcfail_ms(f);
    if (!f->networked) return v;
    for (k = 1; k <= FARM_MAXNODE; k++) {
        const farm_node *n = &f->node[k];
        if (k == f->self || !(f->members & FARM_BIT(k))) continue;
        if (n->link && n->hello_confirms && n->hello_tn == f->tn && (n->hello_members & FARM_BIT(f->self)) &&
            now - n->hello_at < t)
            v += n->votes;
    }
    return v;
}

/*
* Function: vrt$$farm_tick
*
* Description: What the clock does, every FARM_TICK_MS on the circuits' thread
*              (f->m held): hellos, circuits that carried nothing for TIMVCFAIL
*              broken, the coordinator's part, a proposal accepted long ago
*              forgotten, quorum lost - "Quorum lost, blocking activity" - and
*              regained, the rebuild going on, remastering, the joins.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       now        uint64_t     -               IN
*
* Side effects: Through console, coordinate, join_tick, send_hello,
*               vrt$$farm_set_state, vrt$$lock_balance and 3 more: changes
*               g_default_once, g_reg and t_zstatus; writes files, pipes or
*               devices; sends on the network; signals events or other threads;
*               may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_tick(vrt$$farm *f, uint64_t now)
{
    uint64_t tv = vrt$$farm_timvcfail_ms(f);
    unsigned int k;
    int quorum;
    if (!f->networked || f->state == F_STOPPED) return;
    for (k = 1; k <= FARM_MAXNODE; k++) {
        farm_node *n = &f->node[k];
        if (k == f->self || !n->id || !n->link) continue;
        if (now - n->last_rx >= tv) {
            vrt$$net_drop(f, k);           /* TIMVCFAIL: the circuit is broken */
            continue;
        }
        if (now >= n->next_hello) {
            send_hello(f, k, now);
            n->next_hello = now + FARM_HELLO_MS;
        }
    }
    /* a proposal this node accepted and that is never committed (its
     * coordinator went) keeps the node in F_TRANSITION: the next
     * coordinator proposes a higher number, which it accepts */
    coordinate(f, now);
    quorum = votes_heard(f, now) >= vrt$$farm_quorum(f);
    if (f->state == F_RUNNING && !quorum) {
        console(f, "Quorum lost, blocking activity", NULL);
        vrt$$farm_set_state(f, F_HUNG);
    } else if (f->state == F_HUNG && quorum) {
        console(f, "Quorum regained, resuming activity", NULL);
        vrt$$farm_set_state(f, F_RUNNING);
        vrt$$lock_resume(f);
    }
    if (f->state == F_REBUILD && quorum) vrt$$lock_tick(f, now);
    if (f->state == F_RUNNING) vrt$$lock_balance(f, now);
    join_tick(f, now);
}

/* ---- a node ------------------------------------------------------------------ */

/*
* Function: vrt$$farm_new
*
* Description: A node that is not running yet, in a zone of its own, its mutex
*              and condition variables made. SS$_INSFMEM if there is no memory.
*
* Parameters:
*
*       Parameter  Datatype      const/volatile  Input/Output/Both
*       out        vrt$$farm **  -               OUT
*
* Side effects: Through vrt$$zalloc, zone_get: changes g_default_once, g_dm,
*               g_fatal_entered, g_named, g_reg, g_strzone_once, g_zones and
*               t_zstatus; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$farm_new(vrt$$farm **out)
{
    unsigned int z = zone_get();
    vrt$$farm *f;
    *out = NULL;
    if (!z) return SS$_INSFMEM;
    f = (vrt$$farm *) vrt$$zalloc(z, sizeof *f);
    if (!f) return SS$_INSFMEM;
    f->zone = z;
    vrt$$mutex_init(&f->m);
    vrt$$cond_init(&f->cv);
    vrt$$cond_init(&f->ev_cv);
    f->state = F_FORMING;
    f->next_lkid = 1;
    *out = f;
    return SS$_NORMAL;
}

/*
* Function: vrt$$farm_free
*
* Description: Gives a stopped node's memory back (its dispatch thread has
*              ended, its circuits are closed).
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*
* Side effects: Through vrt$$farm_join_gone, vrt$$zfree: changes g_default_once
*               and g_reg; writes files, pipes or devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_free(vrt$$farm *f)
{
    if (f->acc_cfg) vrt$$zfree(f->zone, f->acc_cfg, f->acc_cfg_len + 1);
    if (f->c_cfg) vrt$$zfree(f->zone, f->c_cfg, FARM_CFGMAX + 1);
    while (f->joins) vrt$$farm_join_gone(f, ((farm_joinreq *) f->joins)->jl);
    vrt$$mutex_destroy(&f->m);
    vrt$$zfree(f->zone, f, sizeof *f);
}

/*
* Function: vrt$$farm_default
*
* Description: The process's node, for $ENQ: the one VRT$FARM_START started, or
*              - if there was none - a node of its own: one node, one vote,
*              EXPECTED_VOTES 1, member of transition 1 at once, no circuits.
*              Its locks are the process's, shared with no one, as on a VMS
*              system that is not in a cluster. NULL without memory.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_dm.
*               Through vrt$$farm_free, vrt$$farm_new,
*               vrt$$lock_start_dispatch, vrt$$lock_stop_dispatch: changes
*               g_default_once, g_fatal_entered, g_named, g_reg,
*               g_strzone_once, g_zones and t_zstatus; writes files, pipes or
*               devices; starts threads; signals events or other threads; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
vrt$$farm *vrt$$farm_default(void)
{
    vrt$$farm *f;
    vrt$$mutex_lock(&g_dm);
    f = g_farm;
    vrt$$mutex_unlock(&g_dm);
    if (f) return f;
    if (!VRT$OK(vrt$$farm_new(&f))) return NULL;
    f->self = 1;
    f->node[1].id = 1;
    f->node[1].votes = 1;
    vrt$$move(f->node[1].name, "LOCAL", 6);
    f->expected_votes = 1;
    f->group = 1;
    f->recnxinterval = 20;
    f->timvcfail = 1600;
    f->tn = f->accepted = 1;
    f->members = f->acc_members = FARM_BIT(1);
    f->state = F_RUNNING;
    if (!VRT$OK(vrt$$lock_start_dispatch(f))) {
        vrt$$farm_free(f);
        return NULL;
    }
    vrt$$mutex_lock(&g_dm);
    if (!g_farm) {
        g_farm = f;
        f = NULL;
    }
    vrt$$mutex_unlock(&g_dm);
    if (f) {
        /* another thread was first: its node is the process's */
        vrt$$lock_stop_dispatch(f);
        vrt$$farm_free(f);
    }
    return g_farm;
}

/*
* Function: vrt$$farm_run
*
* Description: Starts node f of a farm: its configuration cfg (cfglen bytes),
*              this node in it by the name self_name, the key from the cluster
*              group number and the password, its incarnation, its dispatch
*              thread and its circuits. It is not a member yet (F_FORMING): the
*              coordinator takes it into the next transition once it reaches
*              enough of the others.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       self_name  char *       const           IN
*       cfg        char *       const           IN
*       cfglen     size_t       -               IN
*       password   char *       const           IN
*
* Side effects: Through cfg_apply, console, vrt$$lock_start_dispatch,
*               vrt$$net_start, vrt$$zalloc, vrt$$zfree: changes
*               g_default_once, g_net_once, g_reg and t_zstatus; writes files,
*               pipes or devices; starts threads; sends on the network; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-30  Bruli       Claude       Becomes a node of a farm under its lock (VRT$FARM_STATE asks)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$$farm_run(vrt$$farm *f, const char *self_name, const char *cfg, size_t cfglen,
                           const char *password)
{
    farm_cfg *c = (farm_cfg *) vrt$$zalloc(f->zone, sizeof *c);
    char name[FARM_NAMELEN + 1], pwd[FARM_PWDLEN + 1];
    size_t plen;
    unsigned int st, k;
    if (!c) return SS$_INSFMEM;
    st = cfg_parse(cfg, cfglen, c);
    plen = norm_password(password, vrt$$strlen(password), pwd);
    if (VRT$OK(st) && (!norm_name(self_name, vrt$$strlen(self_name), name) || !plen)) st = SS$_BADPARAM;
    if (VRT$OK(st)) {
        for (k = 1; k <= FARM_MAXNODE; k++)
            if (c->node[k].id && vrt$$streq(c->node[k].name, name)) break;
        if (k > FARM_MAXNODE) st = SS$_NOSUCHNODE;
        else f->self = k;
    }
    if (VRT$OK(st)) {
        cfg_apply(f, c);
        vrt$$farm_key(f->group, pwd, plen, f->key);
        if (!vrt$$random(&f->incarnation, sizeof f->incarnation)) st = SS$_ABORT;
    }
    vrt$$zfree(f->zone, c, sizeof *c);
    vrt$$fill(pwd, 0, sizeof pwd);
    if (!VRT$OK(st)) return st;
    /* with the node's lock, though no thread of the node runs yet: the
     * program may ask for the state from another thread of its own while
     * this one starts the node (VRT$FARM_STATE) */
    vrt$$mutex_lock(&f->m);
    f->networked = 1;
    f->state = F_FORMING;
    vrt$$mutex_unlock(&f->m);
    st = vrt$$lock_start_dispatch(f);
    if (VRT$OK(st)) {
        vrt$$mutex_lock(&f->m);
        console(f, "Waiting to form or join the farm", NULL);
        vrt$$mutex_unlock(&f->m);
    }
    if (VRT$OK(st)) st = vrt$$net_start(f, f->node[f->self].addr);
    return st;
}

/*
* Function: vrt$$farm_stop_node
*
* Description: Stops node f: its circuits (abrupt: as a node that crashes,
*              without a word to the others), its locks - waiting requests end
*              with an error -, its dispatch thread.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       abrupt     int          -               IN
*
* Side effects: Through vrt$$farm_set_state, vrt$$lock_drop_all,
*               vrt$$lock_stop_dispatch, vrt$$net_stop: changes g_default_once,
*               g_reg and t_zstatus; writes files, pipes or devices; sends on
*               the network; signals events or other threads; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
void vrt$$farm_stop_node(vrt$$farm *f, int abrupt)
{
    if (f->net) vrt$$net_stop(f, abrupt);
    vrt$$mutex_lock(&f->m);
    vrt$$farm_set_state(f, F_STOPPED);
    vrt$$lock_drop_all(f);
    vrt$$mutex_unlock(&f->m);
    vrt$$lock_stop_dispatch(f);
}

/* ---- the routines of the farm (VRT$FARM_*) --------------------------- */

/*
* Function: dsc_text
*
* Description: The text of descriptor d into out (cap bytes with the NUL): its
*              length, or -1 if d is not a text descriptor of a usable class or
*              does not fit.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  const           IN
*       out        char *            -               IN/OUT
*       cap        size_t            -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static long dsc_text(const struct dsc$descriptor *d, char *out, size_t cap)
{
    if (!d || (d->dsc$b_class != DSC$K_CLASS_S && d->dsc$b_class != DSC$K_CLASS_D) ||
        (d->dsc$w_length && !d->dsc$a_pointer) || (size_t) d->dsc$w_length >= cap)
        return -1;
    if (d->dsc$w_length) vrt$$move(out, d->dsc$a_pointer, d->dsc$w_length);
    out[d->dsc$w_length] = 0;
    return (long) d->dsc$w_length;
}

/*
* Function: put_text
*
* Description: n bytes of t into the descriptor d (STR$COPY_R: a dynamic one
*              grows, a fixed one is filled with blanks or cut).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       d          dsc$descriptor *  -               IN/OUT
*       t          char *            const           IN
*       n          size_t            -               IN
*
* Side effects: Through str$copy_r: changes g_default_once, g_fatal_entered,
*               g_reg, g_strzone_once and t_zstatus; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static unsigned int put_text(struct dsc$descriptor *d, const char *t, size_t n)
{
    unsigned short w;
    if (n > 0xFFFFu) return SS$_BUFFEROVF;
    w = (unsigned short) n;
    return str$copy_r(d, &w, t);
}

/*
* Function: vrt$farm_create
*
* Description: A new farm with this node as its only node (VRT$FARM_CREATE): a
*              random cluster group number 1..4095, RECNXINTERVAL 20 and
*              TIMVCFAIL 1600 (the VMS defaults), the node as id 1 with its one
*              vote (EXPECTED_VOTES 1), its configuration into config and a new
*              cluster password of 31 random characters (letters, digits, '$',
*              '_') into password. Nothing is started.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       node       dsc$descriptor *  const           IN
*       address    dsc$descriptor *  const           IN
*       config     dsc$descriptor *  -               IN/OUT
*       password   dsc$descriptor *  -               IN/OUT
*
* Side effects: Through put_text, vrt$$zalloc, vrt$$zfree, zone_get: changes
*               g_default_once, g_dm, g_fatal_entered, g_named, g_reg,
*               g_strzone_once, g_zones and t_zstatus; writes files, pipes or
*               devices; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_create(const struct dsc$descriptor *node, const struct dsc$descriptor *address,
                             struct dsc$descriptor *config, struct dsc$descriptor *password)
{
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$_";
    char nm[FARM_NAMELEN + 2], addr[FARM_ADDRLEN + 2], pwd[FARM_PWDLEN];
    unsigned int z = zone_get(), st, i;
    farm_cfg *c;
    char *t;
    size_t n;
    long nl = dsc_text(node, nm, sizeof nm), al = dsc_text(address, addr, sizeof addr);
    uint16_t g = 0;
    if (nl < 0 || al < 0 || !addr_ok(addr, (size_t) al)) return SS$_BADPARAM;
    if (!z) return SS$_INSFMEM;
    c = (farm_cfg *) vrt$$zalloc(z, sizeof *c);
    t = (char *) vrt$$zalloc(z, FARM_CFGMAX);
    if (!c || !t) {
        if (c) vrt$$zfree(z, c, sizeof *c);
        if (t) vrt$$zfree(z, t, FARM_CFGMAX);
        return SS$_INSFMEM;
    }
    st = norm_name(nm, (size_t) nl, c->node[1].name) ? SS$_NORMAL : SS$_BADPARAM;
    while (VRT$OK(st) && (g == 0 || g > 4095)) {
        if (!vrt$$random(&g, sizeof g)) st = SS$_ABORT;
        g &= 0x0FFFu;
    }
    /* each character uniformly from the 38: bytes of 228 and more are
     * drawn again, 228 being the largest multiple of 38 below 256 */
    for (i = 0; VRT$OK(st) && i < FARM_PWDLEN;) {
        unsigned char r;
        if (!vrt$$random(&r, 1)) st = SS$_ABORT;
        else if (r < 228) pwd[i++] = set[r % 38];
    }
    if (VRT$OK(st)) {
        c->group = g;
        c->recnx = 20;
        c->timvcfail = 1600;
        c->version = 1;
        c->node[1].id = 1;
        vrt$$move(c->node[1].addr, addr, (size_t) al + 1);
        cfg_balance(c);
        n = cfg_write(c, t, FARM_CFGMAX);
        st = n ? put_text(config, t, n) : SS$_BUFFEROVF;
        if (VRT$OK(st)) st = put_text(password, pwd, FARM_PWDLEN);
    }
    vrt$$fill(pwd, 0, sizeof pwd);
    vrt$$zfree(z, c, sizeof *c);
    vrt$$zfree(z, t, FARM_CFGMAX);
    return st;
}

/*
* Function: vrt$farm_join
*
* Description: Adds this node (node, address) to the farm of which the node at
*              member (host:port) is a member - any member (VRT$FARM_JOIN):
*              over a circuit authenticated with the cluster group number group
*              and the cluster password, the member has the farm's coordinator
*              add the node to the configuration with the next transition, the
*              votes balanced anew. On success config holds the farm's
*              configuration with this node in it, to be kept and handed to
*              VRT$FARM_START. SS$_DUPLNAM: another node has the name;
*              SS$_NOSUCHNODE: the member has no quorum; SS$_TIMEOUT: the farm
*              could not take the node in time (its members must have quorum
*              with it too); SS$_NOLISTENER: no connection; SS$_NOPRIV: wrong
*              group or password.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       node       dsc$descriptor *  const           IN
*       address    dsc$descriptor *  const           IN
*       member     dsc$descriptor *  const           IN
*       group      unsigned int      -               IN
*       password   dsc$descriptor *  const           IN
*       config     dsc$descriptor *  -               IN/OUT
*
* Side effects: Through put_text, vrt$$net_join, vrt$$zalloc, vrt$$zfree,
*               zone_get: changes g_default_once, g_dm, g_fatal_entered,
*               g_named, g_net_once, g_reg, g_strzone_once, g_zones and 1 more;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_join(const struct dsc$descriptor *node, const struct dsc$descriptor *address,
                           const struct dsc$descriptor *member, unsigned int group,
                           const struct dsc$descriptor *password, struct dsc$descriptor *config)
{
    char nm[FARM_NAMELEN + 2], name[FARM_NAMELEN + 1], addr[FARM_ADDRLEN + 2], mem[FARM_ADDRLEN + 2];
    char pw[FARM_PWDLEN + 2], pwd[FARM_PWDLEN + 1];
    unsigned char key[FARM_KEYLEN], m[16 + FARM_NAMELEN + FARM_ADDRLEN], *reply;
    long nl = dsc_text(node, nm, sizeof nm), al = dsc_text(address, addr, sizeof addr);
    long ml = dsc_text(member, mem, sizeof mem), pl = dsc_text(password, pw, sizeof pw);
    unsigned int z = zone_get(), st;
    size_t plen, rlen = 0, cap = 32 + FARM_CFGMAX;
    farm_buf b = { m, 0, sizeof m, 0 };
    if (nl < 0 || al < 0 || ml < 0 || pl < 0 || group == 0 || group > 4095 ||
        !norm_name(nm, (size_t) nl, name) || !addr_ok(addr, (size_t) al) || !addr_ok(mem, (size_t) ml))
        return SS$_BADPARAM;
    plen = norm_password(pw, (size_t) pl, pwd);
    vrt$$fill(pw, 0, sizeof pw);
    if (!plen) return SS$_BADPARAM;
    if (!z) return SS$_INSFMEM;
    vrt$$farm_key(group, pwd, plen, key);
    vrt$$fill(pwd, 0, sizeof pwd);
    vrt$$fb_u8(&b, M_JOIN);
    vrt$$fb_str(&b, name, vrt$$strlen(name));
    vrt$$fb_str(&b, addr, (size_t) al);
    reply = (unsigned char *) vrt$$zalloc(z, cap);
    if (!reply) return SS$_INSFMEM;
    st = vrt$$net_join(mem, name, group, key, m, b.n, reply, cap, &rlen);
    vrt$$fill(key, 0, sizeof key);
    if (VRT$OK(st)) {
        farm_buf r = { reply, 0, rlen, 0 };
        char *t = (char *) vrt$$zalloc(z, FARM_CFGMAX);
        size_t tl;
        if (!t) st = SS$_INSFMEM;
        else {
            if (vrt$$fg_u8(&r) != M_JOINED) r.bad = 1;
            st = vrt$$fg_u32(&r);
            (void) vrt$$fg_u32(&r);
            tl = vrt$$fg_str(&r, t, FARM_CFGMAX);
            if (r.bad) st = SS$_ABORT;
            else if (VRT$OK(st)) st = put_text(config, t, tl);
            vrt$$zfree(z, t, FARM_CFGMAX);
        }
    }
    vrt$$zfree(z, reply, cap);
    return st;
}

/*
* Function: vrt$farm_leave
*
* Description: Removes the node node from the farm whose configuration is
*              config (VRT$FARM_LEAVE): this node before it leaves the farm, or
*              a node that is gone for good. The request goes, over a circuit
*              authenticated with the cluster group number of config and the
*              cluster password, to the first member that answers - the node
*              itself first, then the others in the order of their ids - and
*              the coordinator removes it with the next transition, the votes
*              balanced anew. The members must have quorum under the old
*              configuration and under the new one: in a farm of two, the node
*              that votes cannot be removed while it is down (two nodes are not
*              a cluster). A node that is running when it is removed stops
*              being a member and its program is told to forget the farm (its
*              save routine, with an empty text). The farm's last node:
*              SS$_NORMAL at once - there is nobody to tell. SS$_NOSUCHNODE:
*              the node is not in config, or no member with quorum answered;
*              SS$_NOLISTENER: none answered at all; SS$_NOPRIV, SS$_TIMEOUT as
*              with VRT$FARM_JOIN.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       node       dsc$descriptor *  const           IN
*       config     dsc$descriptor *  const           IN
*       password   dsc$descriptor *  const           IN
*
* Side effects: Through vrt$$net_join, vrt$$zalloc, vrt$$zfree, zone_get:
*               changes g_default_once, g_dm, g_fatal_entered, g_named,
*               g_net_once, g_reg, g_strzone_once, g_zones and 1 more; writes
*               files, pipes or devices; sends on the network; may end the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_leave(const struct dsc$descriptor *node, const struct dsc$descriptor *config,
                            const struct dsc$descriptor *password)
{
    char nm[FARM_NAMELEN + 2], name[FARM_NAMELEN + 1], pw[FARM_PWDLEN + 2], pwd[FARM_PWDLEN + 1], *t = NULL;
    unsigned char key[FARM_KEYLEN], m[8 + FARM_NAMELEN], *reply = NULL;
    long nl = dsc_text(node, nm, sizeof nm), pl = dsc_text(password, pw, sizeof pw), tl = -1;
    unsigned int z = zone_get(), st = SS$_NOLISTENER, me = 0, k, pass;
    size_t plen, rlen, cap = 32 + FARM_CFGMAX;
    farm_cfg *c = NULL;
    farm_buf b = { m, 0, sizeof m, 0 };
    if (nl < 0 || pl < 0 || !norm_name(nm, (size_t) nl, name)) return SS$_BADPARAM;
    plen = norm_password(pw, (size_t) pl, pwd);
    vrt$$fill(pw, 0, sizeof pw);
    if (!plen) return SS$_BADPARAM;
    if (!z) return SS$_INSFMEM;
    /* the answer carries the farm's configuration, as a join's */
    c = (farm_cfg *) vrt$$zalloc(z, sizeof *c);
    t = (char *) vrt$$zalloc(z, FARM_CFGMAX + 1);
    reply = (unsigned char *) vrt$$zalloc(z, cap);
    if (c && t) tl = dsc_text(config, t, FARM_CFGMAX + 1);
    if (!c || !t || !reply) st = SS$_INSFMEM;
    else if (tl < 0 || !VRT$OK(cfg_parse(t, (size_t) tl, c))) st = SS$_BADPARAM;
    else {
        for (k = 1; k <= FARM_MAXNODE; k++)
            if (c->node[k].id && vrt$$streq(c->node[k].name, name)) me = k;
        if (!me) st = SS$_NOSUCHNODE;
        else if (c->nnodes == 1) st = SS$_NORMAL;
    }
    if (st == SS$_NOLISTENER) {
        vrt$$farm_key(c->group, pwd, plen, key);
        vrt$$fb_u8(&b, M_LEAVE);
        vrt$$fb_str(&b, name, vrt$$strlen(name));
        /* the node itself first: if it runs, it is a member and passes the
         * request on; then the others. A member without quorum
         * (SS$_NOSUCHNODE) or none at all: the next. */
        for (pass = 0; pass < 2 && (st == SS$_NOLISTENER || st == SS$_NOSUCHNODE); pass++)
            for (k = 1; k <= FARM_MAXNODE; k++) {
                unsigned int r;
                if (!c->node[k].id || (pass == 0) != (k == me)) continue;
                r = vrt$$net_join(c->node[k].addr, name, c->group, key, m, b.n, reply, cap, &rlen);
                if (VRT$OK(r)) {
                    farm_buf a = { reply, 0, rlen, 0 };
                    if (vrt$$fg_u8(&a) != M_JOINED) a.bad = 1;
                    r = vrt$$fg_u32(&a);
                    if (a.bad) r = SS$_ABORT;
                }
                /* a no from a member that could not hear, or had no quorum,
                 * does not replace the answer of a better one */
                if (r != SS$_NOLISTENER || st == SS$_NOLISTENER) st = r;
                if (st != SS$_NOLISTENER && st != SS$_NOSUCHNODE) break;
            }
        vrt$$fill(key, 0, sizeof key);
    }
    vrt$$fill(pwd, 0, sizeof pwd);
    if (c) vrt$$zfree(z, c, sizeof *c);
    if (t) vrt$$zfree(z, t, FARM_CFGMAX + 1);
    if (reply) vrt$$zfree(z, reply, cap);
    return st;
}

/*
* Function: vrt$farm_start
*
* Description: Starts this process as node node of the farm with the
*              configuration config and the cluster password (VRT$FARM_START),
*              before the first $ENQ. save_routine gets the configuration
*              whenever it changes (a join), to be kept; message_routine every
*              console message (%CNXMAN, ...); both with prm, from the farm's
*              dispatch thread. SS$_BADCONTEXT if $ENQ or VRT$FARM_START came
*              first.
*
* Parameters:
*
*       Parameter        Datatype          const/volatile  Input/Output/Both
*       node             dsc$descriptor *  const           IN
*       config           dsc$descriptor *  const           IN
*       password         dsc$descriptor *  const           IN
*       save_routine     vrt$farm_rtn      -               IN
*       message_routine  vrt$farm_rtn      -               IN
*       prm              vms_arg_t         -               IN
*
* Side effects: Changes g_dm.
*               Through vrt$$farm_free, vrt$$farm_new, vrt$$farm_run,
*               vrt$$farm_stop_node, vrt$$zalloc, vrt$$zfree and 1 more:
*               changes g_default_once, g_fatal_entered, g_named, g_net_once,
*               g_reg, g_strzone_once, g_zones and t_zstatus; writes files,
*               pipes or devices; starts threads; sends on the network; signals
*               events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_start(const struct dsc$descriptor *node, const struct dsc$descriptor *config,
                            const struct dsc$descriptor *password, vrt$farm_rtn save_routine,
                            vrt$farm_rtn message_routine, vms_arg_t prm)
{
    char nm[FARM_NAMELEN + 2], pw[FARM_PWDLEN + 2];
    char *cfg;
    long nl = dsc_text(node, nm, sizeof nm), pl = dsc_text(password, pw, sizeof pw), cl;
    unsigned int z = zone_get(), st;
    vrt$$farm *f;
    if (nl < 0 || pl < 0) return SS$_BADPARAM;
    if (!z) return SS$_INSFMEM;
    cfg = (char *) vrt$$zalloc(z, FARM_CFGMAX + 1);
    if (!cfg) return SS$_INSFMEM;
    cl = dsc_text(config, cfg, FARM_CFGMAX + 1);
    st = cl < 0 ? SS$_BADPARAM : vrt$$farm_new(&f);
    if (VRT$OK(st)) {
        f->save = save_routine;
        f->msg = message_routine;
        f->prm = prm;
        vrt$$mutex_lock(&g_dm);
        if (g_farm) st = SS$_BADCONTEXT;
        else g_farm = f;
        vrt$$mutex_unlock(&g_dm);
        if (VRT$OK(st)) {
            st = vrt$$farm_run(f, nm, cfg, (size_t) cl, pw);
            if (!VRT$OK(st)) {
                vrt$$farm_stop_node(f, 1);
                vrt$$mutex_lock(&g_dm);
                g_farm = NULL;
                vrt$$mutex_unlock(&g_dm);
                vrt$$farm_free(f);
            }
        } else {
            vrt$$farm_free(f);
        }
    }
    vrt$$fill(pw, 0, sizeof pw);
    vrt$$zfree(z, cfg, FARM_CFGMAX + 1);
    return st;
}

/*
* Function: vrt$farm_stop
*
* Description: Takes this node out of the farm's circuits (VRT$FARM_STOP); its
*              locks are released (the others notice the circuits close and
*              remove the node after RECNXINTERVAL). $ENQ afterwards:
*              SS$_NOSUCHDEV.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_dm.
*               Through vrt$$farm_stop_node: changes g_default_once, g_reg and
*               t_zstatus; writes files, pipes or devices; sends on the
*               network; signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_stop(void)
{
    vrt$$farm *f;
    vrt$$mutex_lock(&g_dm);
    f = g_farm;
    vrt$$mutex_unlock(&g_dm);
    if (!f || !f->networked) return SS$_NOSUCHNODE;
    vrt$$farm_stop_node(f, 0);
    return SS$_NORMAL;
}

/*
* Function: state_name
*
* Description: The name of a node's state, for VRT$FARM_SHOW.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       s          int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
static const char *state_name(int s)
{
    switch (s) {
    case F_FORMING: return "FORMING";
    case F_TRANSITION: return "STATE TRANSITION";
    case F_REBUILD: return "LOCK REBUILD";
    case F_RUNNING: return "MEMBER";
    case F_HUNG: return "QUORUM LOST";
    default: return "STOPPED";
    }
}

/*
* Function: show_text
*
* Description: The farm as node f sees it, as text into t (cap bytes; f->m
*              held), after SHOW CLUSTER: a line with the node's name, its
*              state and transition, the cluster group number, EXPECTED_VOTES,
*              QUORUM and the votes it counts on; then one line per node of the
*              configuration: id, name, address, VOTES, member or not, circuit.
*              Its length.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       f          vrt$$farm *  -               IN/OUT
*       t          char *       -               IN/OUT
*       cap        size_t       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*   2026-12-28  Bruli       Claude       The lines put together in lines of VMSRT's own, not by snprintf
*
* Copyright: (C) Bruli, 2026
*
*/
static size_t show_text(vrt$$farm *f, char *t, size_t cap)
{
    /* The lines as snprintf wrote them:
     *
     *   Farm: node <name>, <state>, transition <n>, group <n>, EXPECTED_VOTES <n>, QUORUM <n>, votes <n>
     *     <id> <name>          <address>              votes <n> <MEMBER or -> <circuit>
     *
     * a node's id right-aligned in two columns ("%2u"), its name in 15, its
     * address in 40 and the membership in 6, left-aligned ("%-15s"); what
     * is wider than its column is not cut. Every line ends with a line
     * feed. A line that does not fit the caller's text is left out whole,
     * and so are the lines behind it only if they do not fit either. */
    vrt$$line l;
    size_t n = 0, at;
    unsigned int k;
    uint64_t now = vrt$$mono_ms();
    l.n = 0;
    vrt$$line_text(&l, "Farm: node ");
    vrt$$line_text(&l, f->node[f->self].name);
    vrt$$line_text(&l, ", ");
    vrt$$line_text(&l, state_name(f->state));
    vrt$$line_text(&l, ", transition ");
    vrt$$line_num(&l, f->tn, 10);
    vrt$$line_text(&l, ", group ");
    vrt$$line_num(&l, f->group, 10);
    vrt$$line_text(&l, ", EXPECTED_VOTES ");
    vrt$$line_num(&l, f->expected_votes, 10);
    vrt$$line_text(&l, ", QUORUM ");
    vrt$$line_num(&l, vrt$$farm_quorum(f), 10);
    vrt$$line_text(&l, ", votes ");
    vrt$$line_num(&l, votes_heard(f, now), 10);
    vrt$$line_text(&l, "\n");
    if (vrt$$line_put(&l, t, cap)) n = l.n;
    for (k = 1; k <= FARM_MAXNODE && n < cap; k++) {
        const farm_node *d = &f->node[k];
        if (!d->id) continue;
        l.n = 0;
        vrt$$line_text(&l, k < 10 ? "   " : "  ");
        vrt$$line_num(&l, k, 10);
        vrt$$line_text(&l, " ");
        at = l.n;
        vrt$$line_text(&l, d->name);
        vrt$$line_pad(&l, at, 15);
        vrt$$line_text(&l, " ");
        at = l.n;
        vrt$$line_text(&l, d->addr);
        vrt$$line_pad(&l, at, 40);
        vrt$$line_text(&l, " votes ");
        vrt$$line_num(&l, d->votes, 10);
        vrt$$line_text(&l, " ");
        at = l.n;
        vrt$$line_text(&l, (f->members & FARM_BIT(k)) ? "MEMBER" : "-");
        vrt$$line_pad(&l, at, 6);
        vrt$$line_text(&l, " ");
        vrt$$line_text(&l, k == f->self ? "this node" : d->link ? "circuit open" : "no circuit");
        vrt$$line_text(&l, "\n");
        if (vrt$$line_put(&l, t + n, cap - n)) n += l.n;
    }
    return n;
}

/*
* Function: vrt$farm_show
*
* Description: The farm as this process's node sees it, as text into text
*              (VRT$FARM_SHOW, after SHOW CLUSTER; show_text has the lines).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       text       dsc$descriptor *  -               IN/OUT
*
* Side effects: Through put_text, vrt$$farm_default, vrt$$zalloc, vrt$$zfree:
*               changes g_default_once, g_dm, g_fatal_entered, g_named, g_reg,
*               g_strzone_once, g_zones and t_zstatus; writes files, pipes or
*               devices; starts threads; signals events or other threads; may
*               end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_show(struct dsc$descriptor *text)
{
    vrt$$farm *f = vrt$$farm_default();
    char *t;
    size_t n, cap = 256 + (size_t) FARM_MAXNODE * 192;
    unsigned int st;
    if (!f) return SS$_INSFMEM;
    t = (char *) vrt$$zalloc(f->zone, cap);
    if (!t) return SS$_INSFMEM;
    vrt$$mutex_lock(&f->m);
    n = show_text(f, t, cap);
    vrt$$mutex_unlock(&f->m);
    st = put_text(text, t, n);
    vrt$$zfree(f->zone, t, cap);
    return st;
}

/*
* Function: vrt$farm_query
*
* Description: The view of the farm of another process's node - a WOPI server's
*              service, asked by its command line - as text into text
*              (VRT$FARM_QUERY; vrt$farm_show has the lines): of the node named
*              node, or, with node empty, of the first node of config that
*              answers, over a circuit authenticated with the cluster group
*              number of config and the cluster password. A node answers
*              whatever its state - without quorum too. SS$_NOLISTENER: no node
*              answered; SS$_NOSUCHNODE: node is not in config; SS$_NOPRIV:
*              wrong password.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       node       dsc$descriptor *  const           IN
*       config     dsc$descriptor *  const           IN
*       password   dsc$descriptor *  const           IN
*       text       dsc$descriptor *  -               IN/OUT
*
* Side effects: Through put_text, vrt$$net_join, vrt$$zalloc, vrt$$zfree,
*               zone_get: changes g_default_once, g_dm, g_fatal_entered,
*               g_named, g_net_once, g_reg, g_strzone_once, g_zones and 1 more;
*               writes files, pipes or devices; sends on the network; may end
*               the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_query(const struct dsc$descriptor *node, const struct dsc$descriptor *config,
                            const struct dsc$descriptor *password, struct dsc$descriptor *text)
{
    char nm[FARM_NAMELEN + 2], name[FARM_NAMELEN + 1], pw[FARM_PWDLEN + 2], pwd[FARM_PWDLEN + 1], *t = NULL;
    unsigned char key[FARM_KEYLEN], m[8], *reply = NULL;
    long nl = dsc_text(node, nm, sizeof nm), pl = dsc_text(password, pw, sizeof pw), tl = -1;
    unsigned int z = zone_get(), st = SS$_NOLISTENER, want = 0, k;
    size_t plen, rlen, cap = 64 + 256 + (size_t) FARM_MAXNODE * 192;
    farm_cfg *c = NULL;
    farm_buf b = { m, 0, sizeof m, 0 };
    if (nl < 0 || pl < 0 || (nl > 0 && !norm_name(nm, (size_t) nl, name))) return SS$_BADPARAM;
    plen = norm_password(pw, (size_t) pl, pwd);
    vrt$$fill(pw, 0, sizeof pw);
    if (!plen) return SS$_BADPARAM;
    if (!z) return SS$_INSFMEM;
    c = (farm_cfg *) vrt$$zalloc(z, sizeof *c);
    t = (char *) vrt$$zalloc(z, FARM_CFGMAX + 1);
    reply = (unsigned char *) vrt$$zalloc(z, cap);
    if (c && t) tl = dsc_text(config, t, FARM_CFGMAX + 1);
    if (!c || !t || !reply) st = SS$_INSFMEM;
    else if (tl < 0 || !VRT$OK(cfg_parse(t, (size_t) tl, c))) st = SS$_BADPARAM;
    else if (nl > 0) {
        for (k = 1; k <= FARM_MAXNODE; k++)
            if (c->node[k].id && vrt$$streq(c->node[k].name, name)) want = k;
        if (!want) st = SS$_NOSUCHNODE;
    }
    if (st == SS$_NOLISTENER) {
        vrt$$farm_key(c->group, pwd, plen, key);
        vrt$$fb_u8(&b, M_SHOW);
        for (k = 1; k <= FARM_MAXNODE; k++) {
            unsigned int r;
            if (!c->node[k].id || (want && k != want)) continue;
            r = vrt$$net_join(c->node[k].addr, c->node[k].name, c->group, key, m, b.n, reply, cap, &rlen);
            if (VRT$OK(r)) {
                farm_buf a = { reply, 0, rlen, 0 };
                char *v = (char *) vrt$$zalloc(z, cap);
                size_t vl = 0;
                if (vrt$$fg_u8(&a) != M_JOINED) a.bad = 1;
                r = vrt$$fg_u32(&a);
                (void) vrt$$fg_u32(&a);
                if (v) vl = vrt$$fg_str(&a, v, cap);
                if (!v || a.bad) r = v ? SS$_ABORT : SS$_INSFMEM;
                else if (VRT$OK(r)) r = put_text(text, v, vl);
                if (v) vrt$$zfree(z, v, cap);
            }
            if (r != SS$_NOLISTENER || st == SS$_NOLISTENER) st = r;
            if (st != SS$_NOLISTENER) break;
        }
        vrt$$fill(key, 0, sizeof key);
    }
    vrt$$fill(pwd, 0, sizeof pwd);
    if (c) vrt$$zfree(z, c, sizeof *c);
    if (t) vrt$$zfree(z, t, FARM_CFGMAX + 1);
    if (reply) vrt$$zfree(z, reply, cap);
    return st;
}

/*
* Function: vrt$farm_watch
*
* Description: Asks for an AST (astadr with astprm, in user mode) at every
*              change of this node's state (VRT$FARM_WATCH): a member, the
*              quorum lost and regained, a transition. astadr 0 ends it.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       astadr     vrt$ast_rtn  -               IN
*       astprm     vms_arg_t    -               IN
*
* Side effects: Through vrt$$farm_default: changes g_default_once, g_dm,
*               g_fatal_entered, g_named, g_reg, g_strzone_once, g_zones and
*               t_zstatus; writes files, pipes or devices; starts threads;
*               signals events or other threads; may end the process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_watch(vrt$ast_rtn astadr, vms_arg_t astprm)
{
    vrt$$farm *f = vrt$$farm_default();
    if (!f) return SS$_INSFMEM;
    vrt$$mutex_lock(&f->m);
    f->watch = astadr;
    f->watch_prm = astprm;
    vrt$$mutex_unlock(&f->m);
    return SS$_NORMAL;
}

/*
* Function: vrt$farm_state
*
* Description: The state of this process's node as a number (VRT$FARM_STATE):
*              one of VRT$K_FARM_xxx, the state VRT$FARM_SHOW names in its
*              first line. 0 for a process that was not started as a node of a
*              farm (VRT$FARM_START) - asking does not make it one, as
*              VRT$FARM_SHOW would. For a program that acts on the state: a
*              server asks with every probe of its load balancer whether its
*              node is without quorum, and text is nothing to decide by.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_dm.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-30  Bruli       Claude       New: the node's state without text, for a server's health check
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int vrt$farm_state(void)
{
    vrt$$farm *f;
    unsigned int state = 0;
    /* g_dm is kept until the state is read: a node whose start failed is
     * freed only after g_farm no longer names it (VRT$FARM_START), which
     * takes g_dm - so the node read here cannot go away under the read.
     * Nothing takes g_dm with a node's lock held; the order is this one. */
    vrt$$mutex_lock(&g_dm);
    f = g_farm;
    if (f) {
        vrt$$mutex_lock(&f->m);
        if (f->networked) state = (unsigned int) f->state;
        vrt$$mutex_unlock(&f->m);
    }
    vrt$$mutex_unlock(&g_dm);
    return state;
}

VRT$UPPER(vrt$farm_create, VRT$FARM_CREATE);
VRT$UPPER(vrt$farm_join, VRT$FARM_JOIN);
VRT$UPPER(vrt$farm_leave, VRT$FARM_LEAVE);
VRT$UPPER(vrt$farm_start, VRT$FARM_START);
VRT$UPPER(vrt$farm_stop, VRT$FARM_STOP);
VRT$UPPER(vrt$farm_show, VRT$FARM_SHOW);
VRT$UPPER(vrt$farm_query, VRT$FARM_QUERY);
VRT$UPPER(vrt$farm_watch, VRT$FARM_WATCH);
VRT$UPPER(vrt$farm_state, VRT$FARM_STATE);
