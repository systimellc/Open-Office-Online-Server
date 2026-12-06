/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_dump.c - a developer harness for src/one (not shipped, not a worker).
 *
 * Why it exists. The container reader (onestore.c) is pure format logic, so
 * it is developed and checked here on Linux - the same way src/common is -
 * long before it is wired into the Windows worker. This harness reads a .one
 * file whole, opens it, and walks the root file node list printing what it
 * finds, so a real section file confirms the header offsets and the fragment
 * walk against actual bytes. It uses libc freely (printf, malloc); the
 * library it drives does not.
 *
 *   cc -I src/one -Wall -Wextra -o /tmp/one_dump test/one_dump.c src/one/onestore.c
 *   /tmp/one_dump section.one
 */
#include "onestore.h"
#include "one_test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *fnd_name(uint16_t id)
{
    switch (id) {
    case ONE_FND_OBJECT_SPACE_MANIFEST_ROOT:       return "ObjectSpaceManifestRoot";
    case ONE_FND_OBJECT_SPACE_MANIFEST_LIST_REF:   return "ObjectSpaceManifestListReference";
    case ONE_FND_OBJECT_SPACE_MANIFEST_LIST_START: return "ObjectSpaceManifestListStart";
    case ONE_FND_REVISION_MANIFEST_LIST_REF:       return "RevisionManifestListReference";
    case ONE_FND_REVISION_MANIFEST_LIST_START:     return "RevisionManifestListStart";
    case ONE_FND_OBJECT_GROUP_LIST_REF:            return "ObjectGroupListReference";
    case ONE_FND_OBJECT_GROUP_START:               return "ObjectGroupStart";
    case ONE_FND_OBJECT_GROUP_END:                 return "ObjectGroupEnd";
    case ONE_FND_FILE_DATA_STORE_LIST_REF:         return "FileDataStoreListReference";
    case ONE_FND_FILE_DATA_STORE_OBJECT_REF:       return "FileDataStoreObjectReference";
    case ONE_FND_OBJECT_DECL_2_REFCOUNT_X:         return "ObjectDeclaration2RefCountFNDX";
    case ONE_FND_OBJECT_DECL_2_REFCOUNT_2_X:       return "ObjectDeclaration2RefCount2FNDX";
    case ONE_FND_CHUNK_TERMINATOR:                 return "ChunkTerminator";
    default:                                       return "(other)";
    }
}

/* recursion state: the depth drives indentation, and a hard cap stops a
 * crafted file from recursing forever through list references */
typedef struct { int depth; unsigned objects; } ctx;

/* Print a UTF-16LE run as UTF-8 (BMP only - enough to read the text). */
static void print_utf16le(const uint8_t *p, size_t len)
{
    size_t i;
    for (i = 0; i + 1 < len; i += 2) {
        unsigned c = (unsigned) p[i] | ((unsigned) p[i + 1] << 8);
        if (c < 0x80) putchar((int) c);
        else if (c < 0x800) { putchar((int)(0xC0 | (c >> 6))); putchar((int)(0x80 | (c & 0x3F))); }
        else { putchar((int)(0xE0 | (c >> 12))); putchar((int)(0x80 | ((c >> 6) & 0x3F))); putchar((int)(0x80 | (c & 0x3F))); }
    }
}

/* A rich-text node's text is a length-prefixed UTF-16 property
 * (RichEditTextUnicode). Other type-0x7 properties in the same object are
 * binary (formatting runs), so only print ones that are mostly printable. */
static int collect_text(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = data ? (size_t) value->dsc64$q_length : 0;
    int *depth = (int *) user;
    size_t i, printable = 0, chars;
    if (type != ONE_PT_LEN_DATA || len < 2 || (len & 1)) return 1;
    chars = len / 2;
    for (i = 0; i + 1 < len; i += 2) {
        unsigned c = (unsigned) data[i] | ((unsigned) data[i + 1] << 8);
        if (c >= 0x20 || c == 0x09 || c == 0x0A || c == 0x0D) printable++;
    }
    if (printable * 2 < chars) return 1;   /* looks binary, not text */
    for (i = 0; i < (size_t)(*depth + 1); i++) printf("  ");
    printf("text[0x%08X]: \"", prid);
    print_utf16le(data, len);
    printf("\"\n");
    return 1;
}

static int walk_list(const onestore *s, one_fcr list, ctx *c);

/* The OneNote object types ([MS-ONE] 2.2) behind the JCID values, for the
 * dump. The low 16 bits are the type index; the high bits are flags
 * (IsPropertySet etc.), so the whole 32-bit value is matched. */
static const char *jcid_name(uint32_t jcid)
{
    switch (jcid) {
    case 0x00060007: return "jcidSectionNode";
    case 0x00060008: return "jcidPageSeriesNode";
    case 0x0006000B: return "jcidPageNode";
    case 0x0006000C: return "jcidOutlineNode";
    case 0x0006000D: return "jcidOutlineElementNode";
    case 0x0006000E: return "jcidRichTextOENode  <-- text";
    case 0x00060011: return "jcidImageNode";
    case 0x00060022: return "jcidTableNode";
    case 0x0002001E: return "jcidPageMetaData";
    default:         return "";
    }
}

/* print 4-byte (type-5) properties as float and int - these carry element
 * position (OffsetFromParentHoriz/Vert) and size on the page canvas */
static int dump_layout(uint32_t prid, uint8_t type, const struct dsc64$descriptor *value, size_t at, void *user)
{
    const uint8_t *data = (const uint8_t *) value->dsc64$pq_pointer;
    size_t len = data ? (size_t) value->dsc64$q_length : 0;
    int *depth = (int *) user;
    int k;
    for (k = 0; k < *depth + 2; k++) printf("  ");
    if (type == ONE_PT_4BYTES && len == 4) {
        float f; memcpy(&f, data, 4);
        printf("prop 0x%08X  f32=%g  u32=%u\n", prid, (double) f,
               (unsigned)(data[0] | (data[1] << 8) | (data[2] << 16) | ((unsigned) data[3] << 24)));
    } else {
        printf("prop 0x%08X type=0x%X len=%zu\n", prid, type, len);
    }
    return 1;
}

static int print_node(const onestore *s, const one_filenode *node, void *user)
{
    ctx *c = (ctx *) user;
    int i;
    for (i = 0; i < c->depth; i++) printf("  ");
    printf("id=0x%03X size=%u base=%u %s", node->id, node->size, node->base_type, fnd_name(node->id));

    /* FileDataStoreObjectReferenceFND (0x094): ref (FileNodeChunkReference)
     * then a 16-byte guidReference that keys the embedded file */
    if (node->id == 0x094) {
        size_t used = 0;
        one_fcr blob = one_fnd_ref(s, node, &used);
        printf("  blob@%llu(cb=%llu) guidRef=", (unsigned long long) blob.stp, (unsigned long long) blob.cb);
        if (used + 16 <= node->fnd_len) { size_t j; for (j = 0; j < 16; j++) printf("%02X", one_bytes(s)[node->fnd_off + used + j]); }
        printf("\n");
        return 1;
    }

    /* an object declaration carries a ref to its property set, then oid (4)
     * and jcid (4): print the jcid, which names the object's type */
    if (node->id == ONE_FND_OBJECT_DECL_2_REFCOUNT_X || node->id == ONE_FND_OBJECT_DECL_2_REFCOUNT_2_X ||
        node->id == 0x0A4 || node->id == 0x0A5) {
        size_t used = 0;
        one_fcr pset = one_fnd_ref(s, node, &used);
        if (used + 8 <= node->fnd_len) {
            uint32_t jcid = (uint32_t) one_bytes(s)[node->fnd_off + used + 4] |
                            ((uint32_t) one_bytes(s)[node->fnd_off + used + 5] << 8) |
                            ((uint32_t) one_bytes(s)[node->fnd_off + used + 6] << 16) |
                            ((uint32_t) one_bytes(s)[node->fnd_off + used + 7] << 24);
            printf("  jcid=0x%08X %s propset@%llu(cb=%llu)", jcid, jcid_name(jcid),
                   (unsigned long long) pset.stp, (unsigned long long) pset.cb);
            printf("\n");
            /* for positioned page elements (outline, image, ink 0x0006xxxx),
             * dump the 4-byte props as floats to find position/size */
            if (jcid >= 0x00060000 && jcid < 0x00070000) {
                const struct dsc$descriptor *perr = NULL;
                one_propset_parse(s, pset, dump_layout, &c->depth, &perr);
            }
            /* for a rich-text node, decode its property set and print the text */
            if (jcid == 0x0006000E) {
                const struct dsc$descriptor *perr = NULL;
                if (!one_propset_parse(s, pset, collect_text, &c->depth, &perr)) {
                    int k; for (k = 0; k < c->depth + 1; k++) printf("  ");
                    printf("(property set: %.*s)\n", WHY_ARGS(perr));
                }
            }
            c->objects++;
            return 1;
        }
        c->objects++;
    }
    printf("\n");

    /* a base-type-2 node points at a child file node list: follow it */
    if (node->base_type == 2 && c->depth < 16) {
        one_fcr child = one_fnd_ref(s, node, NULL);
        if (one_fcr_is_real(s, child)) {
            ctx deeper = { c->depth + 1, 0 };
            walk_list(s, child, &deeper);
            c->objects += deeper.objects;
        }
    }
    return 1;
}

static int walk_list(const onestore *s, one_fcr list, ctx *c)
{
    const struct dsc$descriptor *err = NULL;
    if (!onestore_walk(s, list, print_node, c, &err)) {
        fprintf(stderr, "walk: %.*s\n", WHY_ARGS(err));
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    FILE *f;
    long len;
    uint8_t *buf;
    onestore s;
    const struct dsc$descriptor *err = NULL;
    ctx c = { 0, 0 };
    int i;

    if (argc != 2) { fprintf(stderr, "usage: %s <file.one>\n", argv[0]); return 2; }
    f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    if (len <= 0) { fprintf(stderr, "empty or unseekable\n"); fclose(f); return 2; }
    buf = malloc((size_t) len);
    if (!buf || fread(buf, 1, (size_t) len, f) != (size_t) len) {
        fprintf(stderr, "read failed\n"); free(buf); fclose(f); return 2;
    }
    fclose(f);

    if (!onestore_open(&s, T64(buf, (size_t) len), &err)) {
        fprintf(stderr, "onestore_open: %.*s\n", WHY_ARGS(err)); free(buf); return 1;
    }
    printf("OneNote %s, %ld bytes\n", s.is_toc ? ".onetoc2 (notebook TOC)" : ".one (section)", len);
    printf("guidFile:");
    for (i = 0; i < 16; i++) printf("%02X", s.guid_file[i]);
    printf("\nroot list: stp=%llu cb=%llu\n", (unsigned long long) s.root_list.stp,
           (unsigned long long) s.root_list.cb);
    printf("object tree (base-2 references followed):\n");
    walk_list(&s, s.root_list, &c);
    printf("%u object declaration(s) found\n", c.objects);
    free(buf);
    return 0;
}
