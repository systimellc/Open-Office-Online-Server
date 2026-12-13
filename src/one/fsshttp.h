/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * fsshttp.h - the XML of MS-FSSHTTP around a cobalt answer
 *
 * Through WOPI, a cobalt request (ExecuteCellStorageRequest,
 * ExecuteCellStorageRelativeRequest) is not the bare binary request of
 * [MS-FSSHTTPB]: MS-WOPI says its body is "content that conforms to the
 * Body element specified in [MS-FSSHTTP] section 2.2.2.1", and its answer
 * the Body element of 2.2.2.2 - XML (RequestVersion and RequestCollection;
 * ResponseVersion and ResponseCollection), in which a Cell sub-request
 * carries the binary request and a sub-response the binary answer. The
 * binary goes either as base64 text in SubRequestData / SubResponseData or,
 * MTOM-style, as a MIME part that an xop:Include names; Microsoft's own
 * inspector of this traffic reads all three forms of an answer - the Body's
 * content, a whole SOAP envelope, a MIME multipart with XOP parts - and so
 * does this reader. SharePoint Server 2019 sends a fourth: the MIME message
 * whole, its own headers (a Content-Type of multipart/related, which names
 * the boundary) before the multipart body, though its HTTP answer's
 * Content-Type says text/html; this reader takes that too. The service
 * builds the request (src/common/wopi.c,
 * wopi_cobalt); the answer is read here, in the sandboxed worker, because it
 * is input from outside like any file from the host.
 */
#ifndef WOPI_FSSHTTP_H
#define WOPI_FSSHTTP_H

#include "onestore.h"

/* 1 if body begins as an answer through WOPI can: XML (a '<', after an
 * optional UTF-8 byte order mark and white space), a MIME multipart (a
 * line that begins "--") or a MIME message (a Content-Type or MIME-Version
 * header first). Looks at those first bytes only. */
int fsshttp_is_answer(const struct dsc64$descriptor *body);

/* The binary [MS-FSSHTTPB] answer inside the answer body: the data of the
 * first sub-response - base64 text decoded, or the MIME part its xop:Include
 * names by Content-ID. Returns
 *   ONE_S_OK        with it in *bin, a 64-bit string allocated in zone
 *                   (dsc64_get1; dsc64_free1(bin, zone) or the zone gives it
 *                   back);
 *   ONE_E_REJECTED  when the answer reports an error in its XML - a SOAP
 *                   fault, an ErrorCode on ResponseVersion or Response, a
 *                   sub-response whose ErrorCode is not "Success": *why says
 *                   where and code (a class D string) receives the error
 *                   code's text, its letters and digits only, at most 64;
 *   ONE_E_CORRUPT   when the body cannot be read (*why says why) - also an
 *                   XML document type declaration, an entity other than the
 *                   five predefined ones, or a CDATA section, none of which
 *                   such an answer has and all of which are refused rather
 *                   than interpreted;
 *   ONE_E_NOMEM     when the zone cannot hold the binary.
 * Nothing is allocated except on ONE_S_OK. */
unsigned int fsshttp_unwrap(unsigned int zone, const struct dsc64$descriptor *body, struct dsc64$descriptor *bin,
                            struct dsc$descriptor *code, const struct dsc$descriptor **why);

#endif /* WOPI_FSSHTTP_H */
