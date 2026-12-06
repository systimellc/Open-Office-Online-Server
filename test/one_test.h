/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * one_test.h - what the OneNote test programs share for printing. The
 * library reports a failure's reason as a pointer to a constant descriptor
 * (ONE_WHY, onestore.h) and takes text as descriptors; a test prints with
 * printf and writes its texts as C literals, so the two small bridges are
 * here, once. Test code: libc is fine.
 */
#ifndef ONE_TEST_H
#define ONE_TEST_H

#include <string.h>
#include "dsc.h"

/* a reason as the two arguments of printf's "%.*s"; "?" if none was given */
#define WHY_ARGS(w) ((w) ? (int) (w)->dsc$w_length : 1), ((w) ? (w)->dsc$a_pointer : "?")

/* a C string of the test as the text the library takes - 64-bit data, as a
 * run's text has no length limit (onemodel.h): a view, not a copy, so the
 * string must outlive the call - a literal or a local does */
static inline const struct dsc64$descriptor *T(struct dsc64$descriptor *v, const char *z)
{
    dsc64_view(v, z, strlen(z));
    return v;
}

/* A C block of the test as the descriptor the library takes - 64-bit for
 * an image or other data (T64), 32-bit for a string of bytes (T32). A
 * compound literal: it lives to the end of the enclosing block, which
 * covers the call it is written in. Tests only; the product builds its
 * views with dsc64_view / dsc_view, which check their arguments. */
#ifndef T64
#define T64(p, n) (&(struct dsc64$descriptor){ 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, -1, (uint64_t) (n), (char *) (p) })
#define T32(p, n) (&(struct dsc$descriptor){ (unsigned short) (n), DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (p) })
#endif

#ifdef WOPI_ONEMODEL_H
/* one_doc_save with the image as an address and a length - the form these
 * tests index, compare with memcmp and write to a file. The image is a
 * 64-bit string in the document's zone (onemodel.h); the tests let the zone
 * give it back. */
static inline unsigned int t_save(one_doc *doc, one_rand_fn rnd, uint8_t **image, size_t *len,
                                  const struct dsc$descriptor **why)
{
    struct dsc64$descriptor d;
    unsigned int st = one_doc_save(doc, rnd, &d, why);
    *image = (uint8_t *) d.dsc64$pq_pointer;
    *len = (size_t) d.dsc64$q_length;
    return st;
}
#endif

#endif /* ONE_TEST_H */
