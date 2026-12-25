/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <xcb/xcb.h>

xcb_window_t rootWindow(xcb_connection_t* conn);
xcb_window_t parentWindow(xcb_connection_t* conn, xcb_window_t window);
xcb_window_t focusedWindow(xcb_connection_t* conn);
