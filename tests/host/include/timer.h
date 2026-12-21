/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Stands in for src/include/timer.h in the host unit tests: that one reads the
 * RISC-V timer in inline functions. A test that builds a driver which waits
 * defines these functions itself.
 */
#pragma once

#include <types.h>

void udelay(uint64_t us);
void timeout_start(uint64_t *timeout, uint64_t us);
bool timeout_expired(const uint64_t *timeout);
