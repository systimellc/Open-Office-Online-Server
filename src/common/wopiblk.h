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
 * wopiblk.h - the block ids of the WOPI server's control blocks
 *
 * A control block (base/src/common/dsc.h, "control blocks") carries the id
 * of its type in its head, and every function that is handed one checks
 * it. The base library, which the server shares with the mail client,
 * numbers its own types from 1 to 255; a program numbers its types from
 * BLK$K_PROGRAM on, in a list of its own - this one - so that no type of
 * the server shares an id with a type of the base, and no two types of the
 * server share one either. The mail client has its list, and may use the
 * same numbers: the two programs never hand each other a block.
 *
 * Each type's header (or the source that holds a type no other file sees)
 * includes this file and names the type's id as <type>_BID, which the
 * BLK_ macros of dsc.h find by the type's name.
 *
 * The ids are not stored anywhere outside the process: a new type goes to
 * the end, but an id may change from one build to the next.
 */
#ifndef WOPIBLK_H
#define WOPIBLK_H

#include "dsc.h"

enum {
    BLK$K_CONFIG = BLK$K_PROGRAM, /* config       config.h     */
    BLK$K_EXT_ENTRY,     /* ext_entry    config.h     */
    BLK$K_HTTP_GET,      /* http_get     plat.h       */
    BLK$K_CFI,           /* cfi          wopi.h       */
    BLK$K_WOPI_TRACE,    /* wopi_trace   wopi.h       */
    BLK$K_CHILD_ACC,     /* child_acc    wopi.c       */
    BLK$K_SESSION,       /* session      session.h    */
    BLK$K_VSRC,          /* vsrc         viewer.h     */
    BLK$K_EDITDOC,       /* editdoc      app.c        */
    BLK$K_DOC_RES,       /* doc_res      app.c        */
    BLK$K_WARM_ONE,      /* warm_one     app.c        */
    BLK$K_FONTLISTS,     /* fontlists    app.c        */
    BLK$K_NB_NODE,       /* nb_node      app.c        */
    BLK$K_NB_LIST,       /* nb_list      app.c        */
    BLK$K_NB_IX,         /* nb_ix        app.c        */
    BLK$K_BSHOW,         /* bshow        app.c        */
    BLK$K_ONE_REGISTER,  /* one_register onetoc.h     */
    BLK$K_GDI_LIST,      /* gdi_list     lokworker.c  */
    BLK$K_OPTS,          /* opts         setup.c      */
    BLK$K_WFRD,          /* wfrd         wframe.h     */
    BLK$K_RQ,            /* rq           app.h        */
    BLK$K_NOTEBOOK,      /* notebook     app.c        */
    BLK$K_ONESTORE,      /* onestore     onestore.h   */
    BLK$K_ONE_PKG_EDIT,  /* one_pkg_edit onepkg.h     */
    BLK$K_ONE_PKG_OBJ,   /* one_pkg_object onepkg.h   */
    BLK$K_ONE_REV_OBJ,   /* one_rev_obj  onerev.h     */
    BLK$K_ONE_NODE,      /* one_node     onemodel.h   */
    BLK$K_ONE_DOC,       /* one_doc      onemodel.c   */
    BLK$K_BOBJ,          /* bobj         onemodel.c   */
    BLK$K_FILEDATA,      /* filedata     onemodel.c   */
    BLK$K_PEND,          /* pend         onemodel.c   */
    BLK$K_IMG,           /* img          onerev.c     */
    BLK$K_PK,            /* pk           onepkg.c     */
    BLK$K_PKW,           /* pkw          onepkg.c     */
    BLK$K_ONENEW_FIND,   /* onenew_find  app.c        */
    BLK$K_NPAGE,         /* npage        onepkg.c     */
    BLK$K_NCHANGE,       /* nchange      onepkg.c     */
    BLK$K_ONE_OUTLINE_SPEC, /* one_outline_spec  onepkg.h  */
    BLK$K_ONE_TOC,       /* one_toc      onetoc.c     */
    BLK$K_TBUILDER,      /* tbuilder     onetoc.c     */
    BLK$K_TOC_CAPCTX,    /* capctx       onetoc.c     */
    BLK$K_GRPCTX,        /* grpctx       onerev.c     */
    BLK$K_BUILDER,       /* builder      onemodel.c   */
    BLK$K_MODEL_CAPCTX,  /* capctx       onemodel.c   */
    BLK$K_EDIT_PERSON,   /* edit_person  app.c        */
    BLK$K_CHWHO,         /* chwho        onepkg.c     */
    BLK$K_ONE_INK_SPEC,  /* one_ink_spec onepkg.h     */
    BLK$K_CHFILES,       /* chfiles      onepkg.c     */
    BLK$K_ONE_NOTE_TAG,  /* one_note_tag onemodel.h   */
    BLK$K_NCOPY,         /* ncopy        onepkg.c     */
    BLK$K_NLEVEL         /* nlevel       onepkg.c     */
};

#endif
