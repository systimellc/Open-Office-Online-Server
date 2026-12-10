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
 * farm_shim.c (TEST ONLY) - what test/vrt_test.c asks of the DLM mock,
 * answered by the farm lock manager, so that the whole $ENQ/$DEQ test
 * runs against the farm too (make test/vrt_test_farm): the process is a
 * node of its own, its locks mastered on itself.
 *   dlm_mock_resource_count  the resources the node masters
 *   dlm_mock_lock_delay_ms   a hook of the mock that delays the return of
 *                            dlm_ls_lock; the farm delivers every
 *                            completion through its dispatch thread, so the
 *                            race it provokes exists without it
 */
#include "vrt_farm.h"

volatile int dlm_mock_lock_delay_ms;

int dlm_mock_resource_count(void);

/*
* Function: dlm_mock_resource_count
*
* Description: The resources the process's node masters (tests).
*
* Parameters:
*
*       None
*
* Side effects: Through vrt$$farm_default: starts threads.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-10  Bruli       Claude       New (the $ENQ test on the farm)
*
* Copyright: (C) Bruli, 2026
*
*/
int dlm_mock_resource_count(void)
{
    vrt$$farm *f = vrt$$farm_default();
    return f ? vrt$$farm_resource_count(f) : -1;
}
