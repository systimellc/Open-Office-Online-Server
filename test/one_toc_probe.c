/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Probe: dump every property of every object in a .onetoc2 so we can see which
 * property holds a register's display name and which holds its .one filename.
 * Libc harness. */
#include "onestore.h"
#include "one_test.h"
#include <stdio.h>
#include <stdlib.h>

static int prop_cb(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = data ? (size_t) value->dsc64$q_length : 0;
    size_t i, show = len < 48 ? len : 48;
    printf("    prid=0x%08X type=0x%X len=%zu  hex=", prid, type, len);
    for (i = 0; i < show; i++) printf("%02X", data[i]);
    printf("  ascii=\"");
    for (i = 0; i < show; i++) putchar(data[i] >= 32 && data[i] < 127 ? data[i] : '.');
    printf("\"");
    /* if it looks like UTF-16LE text, decode the BMP part */
    if (type == ONE_PT_LEN_DATA && len >= 2 && (len % 2) == 0) {
        int printable = 1;
        for (i = 0; i + 1 < len; i += 2) if (data[i + 1] != 0 && data[i + 1] > 0x05) { printable = 0; break; }
        if (printable) {
            printf("  u16=\"");
            for (i = 0; i + 1 < len; i += 2) { unsigned c = data[i] | (data[i+1]<<8); if (c>=32&&c<127) putchar((int)c); else if(c) putchar('.'); }
            printf("\"");
        }
    }
    printf("\n");
    return 1;
}

static int cb(const onestore *s, const one_filenode *node, void *user)
{
    if (node->id == 0x02D || node->id == 0x02E || node->id == 0x0A4 || node->id == 0x0A5) {
        size_t used = 0;
        one_fcr pset = one_fnd_ref(s, node, &used);
        if (used + 8 <= node->fnd_len) {
            uint32_t jcid = (uint32_t) one_bytes(s)[node->fnd_off+used+4] | ((uint32_t)one_bytes(s)[node->fnd_off+used+5]<<8) |
                            ((uint32_t)one_bytes(s)[node->fnd_off+used+6]<<16) | ((uint32_t)one_bytes(s)[node->fnd_off+used+7]<<24);
            const struct dsc$descriptor *err = NULL;
            printf("object jcid=0x%08X:\n", jcid);
            one_propset_parse(s, pset, prop_cb, NULL, &err);
        }
    }
    if (node->base_type == 2) {
        one_fcr child = one_fnd_ref(s, node, NULL);
        if (one_fcr_is_real(s, child)) { const struct dsc$descriptor *err = NULL; onestore_walk(s, child, cb, NULL, &err); }
    }
    return 1;
}

int main(int argc, char **argv)
{
    FILE *f; long len; uint8_t *d; onestore s; const struct dsc$descriptor *err = NULL;
    if (argc != 2) { fprintf(stderr, "usage: %s file.onetoc2\n", argv[0]); return 2; }
    f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f,0,SEEK_END); len=ftell(f); fseek(f,0,SEEK_SET);
    d = malloc(len); if (fread(d,1,len,f)!=(size_t)len) return 2; fclose(f);
    if (!onestore_open(&s, T64(d, len), &err)) { fprintf(stderr, "%.*s\n", WHY_ARGS(err)); return 1; }
    onestore_walk(&s, s.root_list, cb, NULL, &err);
    free(d);
    return 0;
}
