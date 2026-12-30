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
 * vrt$routines.h - VMSRT extensions (facility VRT$)
 *
 * Routines that have no OpenVMS counterpart but are needed to work
 * consistently with descriptors on Linux: building, addressing, slicing
 * and copying contiguous (CLASS_A) and non-contiguous (CLASS_NCA) arrays,
 * allocating them in named zones, and inspecting the runtime state.
 */
#ifndef __VRT_ROUTINES_LOADED
#define __VRT_ROUTINES_LOADED 1

#include <stdint.h>
#include "vrtdef.h"
#include "descrip.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- array descriptors --------------------------------------------- */
/* The most dimensions an array descriptor has, and the most the routines
 * below take: 255. OpenVMS names no such limit. DSC$B_DIMCT is an unsigned
 * byte - "number of dimensions, n" in the calling standard, unsigned char
 * in <descrip.h> - so 255 is what a descriptor can say, and any number from
 * 1 to 255 is one that another language may hand over. (A language stops
 * sooner: BASIC allows an array 32 dimensions.)
 * The name says whose the constant is. Up to the server's 1.0.1950 it was
 * DSC$K_MAX_DIMCT, in descrip.h: a name of the form OpenVMS gives the
 * constants of its descriptors, for one that OpenVMS does not have - who
 * knows OpenVMS looks it up there and does not find it, and who does not
 * takes it for a rule of OpenVMS. The value read 31 up to 1.0.1930: one
 * fewer than BASIC allows, so that an array BASIC can declare ended the
 * process here. */
#define VRT$K_MAX_DIMCT    255

typedef unsigned int (*vrt$array_cb)(char *element, const int *subscripts,
                                     void *user_arg);

/* Build an array descriptor (storage DSC$K_A_SIZE(dimct) bytes).
 * class_code DSC$K_CLASS_A (multipliers) or DSC$K_CLASS_NCA (strides);
 * column_major != 0 stores by columns (FORTRAN order).                */
unsigned int vrt$array_init(void *descriptor, unsigned int class_code,
                            unsigned int dtype, unsigned int element_length,
                            char *base, unsigned int dimct,
                            const int *lower_bounds, const int *upper_bounds,
                            int column_major);
unsigned int vrt$array_elem(const void *descriptor, const int *subscripts,
                            char **element_address);
unsigned int vrt$array_bounds(const void *descriptor, unsigned int dimension,
                              int *lower_bound, int *upper_bound);
unsigned int vrt$array_count(const void *descriptor, uint64_t *element_count);
unsigned int vrt$array_iterate(const void *descriptor, vrt$array_cb callback,
                               void *user_arg);
/* Strided view (lo..hi step) of an A or NCA array as NCA descriptor;
 * step may be negative (reversed).                                    */
unsigned int vrt$array_section(void *nca_descriptor, const void *source,
                               const int *lo, const int *hi, const int *step);
/* Element-wise copy in subscript order; counts and lengths must match */
unsigned int vrt$array_copy(void *destination, const void *source);
/* Allocate descriptor and data (contiguous, CLASS_A) in a zone        */
unsigned int vrt$array_alloc(const unsigned int *zone_id, unsigned int dtype,
                             unsigned int element_length, unsigned int dimct,
                             const int *lower_bounds, const int *upper_bounds,
                             int column_major,
                             struct dsc$descriptor_a **descriptor);
unsigned int vrt$array_free(const unsigned int *zone_id,
                            struct dsc$descriptor_a *descriptor);

/* ---- zones -------------------------------------------------------- */
/* Asks the kernel (/proc/self/maps) or the memory manager (VirtualQuery)
 * whether every area of the zone and its control block is mapped
 * read/write without execute permission, the areas with the zone name,
 * and is followed by a guard page that allows no access. SS$_NORMAL, or
 * SS$_ABORT if one of them is not as it was made.                      */
unsigned int vrt$zone_check_nx(const unsigned int *zone_id);
/* Verify header and trailer of one allocated block (base_address is
 * the address of the pointer, as for LIB$FREE_VM). LIB$_BADTAGVAL if
 * the block or a neighbour is damaged.                                 */
unsigned int vrt$vm_check(const void *base_address, const unsigned int *zone_id);
/* Zone usage counters */
unsigned int vrt$zone_stats(const unsigned int *zone_id,
                            uint64_t *bytes_mapped, uint64_t *bytes_in_use,
                            uint64_t *blocks_in_use);

/* ---- program errors ------------------------------------------------ */
/* A descriptor that is not what a routine takes - a class or a data type
 * it does not read, a length without a pointer, a dynamic string whose
 * block is damaged or is not STR$'s, a varying string longer than its
 * maximum - and a required argument that is missing are not errors of the
 * data a program works on. They are errors of the PROGRAM: no status would
 * make it right, and going on would act on memory nobody can vouch for.
 * So VMSRT does not answer them with a status. It writes a report and ENDS
 * THE PROCESS, where the error is found, so that the call stack and a dump
 * show the code to be fixed. (On OpenVMS these conditions are signalled;
 * with no handler the image ends with a traceback.)
 *
 * The report: a first line in the form of an OpenVMS message - the
 * condition, its text, the routine, what is wrong ("%STR-F-ILLSTRCLA,
 * illegal string class - STR$COPY_DX: the class is no string class") -,
 * the fields of the descriptor, and the call stack. By default it goes to
 * the standard error stream, and the process ends with abort (Linux: a
 * core dump where they are enabled) or RaiseFailFastException (Windows:
 * Windows Error Reporting, a crash dump where one is configured).
 *
 * A program that has a report of its own - a service that writes a log -
 * sets it here. The handler gets the first line, the descriptor (NULL if
 * the error is no descriptor) and its form (32 or 64; 0 when there is no
 * descriptor to show). It writes the report and ends the process; it must
 * not return - if it does, VMSRT ends the process all the same. NULL sets
 * the default back.                                                      */
typedef void (*vrt$fatal_handler)(const struct dsc$descriptor *first_line,
                                  const void *descriptor, int bits);
void         vrt$set_fatal_handler(vrt$fatal_handler handler);
/* Whether the STR$ routines can read the string d describes: SS$_NORMAL,
 * or the condition they would end the process with. This routine itself
 * never ends the process: it is for a program that checks a descriptor
 * before it uses it and reports a bad one in its own way.               */
unsigned int vrt$str_check(const struct dsc$descriptor *d);

/* ---- access modes ------------------------------------------------- */
unsigned int vrt$get_mode(void);          /* PSL$C_KERNEL .. PSL$C_USER  */
unsigned int vrt$arg_count(void);         /* args of current $CMxxx call */
unsigned int vrt$last_fault(int *signal_number, void **fault_address);
/* which: 0 current, 1 authorised, 2 permanent privileges */
uint64_t     vrt$get_privs(int which);
/* AST limit of the process (the UAF quota ASTLM); 0 = no limit */
unsigned int vrt$set_astlm(unsigned int limit, unsigned int *previous);

/* ---- lock manager ------------------------------------------------- */
/* Lockspace name (default VMSRT or env VRT_LOCKSPACE); before 1st $ENQ */
unsigned int vrt$set_lockspace(const struct dsc$descriptor *name);

/* ---- the farm: an OpenVMS Cluster of servers that share nothing -------
 * The lock manager of $ENQ/$DEQ, distributed over the nodes of a farm
 * (src/vrt_farm.h has the definitions; README, "The farm"). The farm's
 * configuration is text the program keeps (the WOPI server: in the
 * registry) and hands back to VRT$FARM_START; the cluster password is
 * kept apart from it, as CLUSTER_AUTHORIZE.DAT is.                      */
/* text routines: the configuration to keep (after every change of it),
 * and the node's console messages (%CNXMAN, ...). Called from the
 * farm's own thread, never with a lock of the farm held.               */
typedef void (*vrt$farm_rtn)(const struct dsc$descriptor *text, vms_arg_t prm);
/* A farm of one node, this one: its configuration (cluster group number,
 * EXPECTED_VOTES, RECNXINTERVAL, TIMVCFAIL, the node) and a new cluster
 * password. Nobody chooses votes: the farm gives them (an odd number of
 * voting nodes), and no node is the master.                           */
unsigned int vrt$farm_create(const struct dsc$descriptor *node, const struct dsc$descriptor *address,
                             struct dsc$descriptor *config, struct dsc$descriptor *password);
/* Adds this node to the farm that member (host:port, any of its nodes)
 * belongs to and returns the farm's configuration with this node in it. */
unsigned int vrt$farm_join(const struct dsc$descriptor *node, const struct dsc$descriptor *address,
                           const struct dsc$descriptor *member, unsigned int group,
                           const struct dsc$descriptor *password, struct dsc$descriptor *config);
/* Removes node from the farm of configuration config: this node before
 * it leaves, or one that is gone for good. Any member that is up takes
 * the request; the farm balances its votes anew.                     */
unsigned int vrt$farm_leave(const struct dsc$descriptor *node, const struct dsc$descriptor *config,
                            const struct dsc$descriptor *password);
/* Starts this node of the farm; before the first $ENQ. Without it the
 * process is a node of its own, with nothing to share.                */
unsigned int vrt$farm_start(const struct dsc$descriptor *node, const struct dsc$descriptor *config,
                            const struct dsc$descriptor *password, vrt$farm_rtn save_routine,
                            vrt$farm_rtn message_routine, vms_arg_t prm);
/* Leaves the farm's circuits; this node's locks are released.          */
unsigned int vrt$farm_stop(void);
/* The farm as this node sees it, as text (SHOW CLUSTER).               */
unsigned int vrt$farm_show(struct dsc$descriptor *text);
/* The farm as the node named node (empty: the first of config that
 * answers) sees it - another process's node, a server's service.       */
unsigned int vrt$farm_query(const struct dsc$descriptor *node, const struct dsc$descriptor *config,
                            const struct dsc$descriptor *password, struct dsc$descriptor *text);
/* An AST at every change of this node's state (member, quorum lost ...) */
unsigned int vrt$farm_watch(vrt$ast_rtn astadr, vms_arg_t astprm);
/* This node's state, as a number: what VRT$FARM_SHOW names in its first
 * line, for a program that acts on the state and must not read text to
 * learn it - a server that tells its load balancer that it has lost
 * quorum. 0: the process was not started as a node of a farm; asking
 * does not make it one.                                                */
#define VRT$K_FARM_FORMING      1   /* FORMING: not a member yet           */
#define VRT$K_FARM_TRANSITION   2   /* STATE TRANSITION: took a proposal   */
#define VRT$K_FARM_REBUILD      3   /* LOCK REBUILD: member, the lock
                                       database is being rebuilt           */
#define VRT$K_FARM_MEMBER       4   /* MEMBER: with quorum                 */
#define VRT$K_FARM_QUORUM_LOST  5   /* QUORUM LOST: member without quorum,
                                       "%CNXMAN, Quorum lost, blocking
                                       activity" - nothing is granted      */
#define VRT$K_FARM_STOPPED      6   /* STOPPED: it left the circuits       */
unsigned int vrt$farm_state(void);

#ifdef __cplusplus
}
#endif

#ifndef VRT$BUILD
#define VRT$ARRAY_INIT     vrt$array_init
#define VRT$ARRAY_ELEM     vrt$array_elem
#define VRT$ARRAY_BOUNDS   vrt$array_bounds
#define VRT$ARRAY_COUNT    vrt$array_count
#define VRT$ARRAY_ITERATE  vrt$array_iterate
#define VRT$ARRAY_SECTION  vrt$array_section
#define VRT$ARRAY_COPY     vrt$array_copy
#define VRT$ARRAY_ALLOC    vrt$array_alloc
#define VRT$ARRAY_FREE     vrt$array_free
#define VRT$ZONE_CHECK_NX  vrt$zone_check_nx
#define VRT$ZONE_STATS     vrt$zone_stats
#define VRT$VM_CHECK       vrt$vm_check
#define VRT$SET_FATAL_HANDLER vrt$set_fatal_handler
#define VRT$STR_CHECK      vrt$str_check
#define VRT$GET_MODE       vrt$get_mode
#define VRT$ARG_COUNT      vrt$arg_count
#define VRT$LAST_FAULT     vrt$last_fault
#define VRT$GET_PRIVS      vrt$get_privs
#define VRT$SET_ASTLM      vrt$set_astlm
#define VRT$SET_LOCKSPACE  vrt$set_lockspace
#define VRT$FARM_CREATE    vrt$farm_create
#define VRT$FARM_JOIN      vrt$farm_join
#define VRT$FARM_LEAVE     vrt$farm_leave
#define VRT$FARM_START     vrt$farm_start
#define VRT$FARM_STOP      vrt$farm_stop
#define VRT$FARM_SHOW      vrt$farm_show
#define VRT$FARM_QUERY     vrt$farm_query
#define VRT$FARM_WATCH     vrt$farm_watch
#define VRT$FARM_STATE     vrt$farm_state
#endif

#endif
