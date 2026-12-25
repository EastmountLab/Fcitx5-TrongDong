/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

enum { TD_KEYMAP_LIMIT = 1048576 };

uint32_t td_shim_keymap_hash(const char* data, size_t len);
int td_shim_read_keymap_cache(int* out_fd, uint32_t* base, uint32_t* count, uint32_t* policy_generation, uint32_t* keymap_mode, uint32_t* object_ids, size_t max_ids,
                             size_t* object_count, uint32_t stock_hash, uint32_t stock_size, uint64_t client_inode, int preferred_mode);
int td_shim_read_app_config(uint64_t client_inode, uint32_t* keymap_mode, uint32_t* keymap_layout, uint32_t* keymap_variant);
