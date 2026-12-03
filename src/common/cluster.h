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
 * cluster.h - naming for the cluster-wide edit lock (server farm)
 *
 * When more than one WOPI server runs behind a load balancer, only one of
 * them should own a given document's edit worker at a time. The WOPI host's
 * own Lock/Unlock already enforces that across servers (a second server's
 * Lock gets 409); the cluster lock here is an explicit, local short-circuit
 * so a second server refuses the edit before any host round-trip, and the
 * seam where a true distributed lock manager can be attached.
 *
 * The default build is single node: the lock is always granted. A farm
 * sets ClusterLockDir to shared storage visible to every server - a
 * Cluster Shared Volume, or any SMB share on the failover cluster - where a
 * per-document lock file coordinates them (plat_clock_* in plat.h). The
 * same plat_clock_* contract can instead be implemented over the Windows
 * Failover Cluster API, or an OpenVMS-style $ENQ, without touching callers.
 *
 * This file is only the naming (pure, unit-tested): the hash of a document
 * identity and the lock-file path. The locking itself is the platform's.
 */
#ifndef WOPI_CLUSTER_H
#define WOPI_CLUSTER_H

#include "dsc.h"
#include "config.h"

/* FNV-1a 64-bit of the bytes - a lock-file name, never a security hash */
uint64_t cluster_hash(const struct dsc$descriptor *s);

/* build <ClusterLockDir><sep><16 hex of hash(name)>.lock into out; returns
 * 0 when no ClusterLockDir is configured (single node) */
int cluster_lock_path(const config *c, const struct dsc$descriptor *name, struct dsc$descriptor *out);

#endif
