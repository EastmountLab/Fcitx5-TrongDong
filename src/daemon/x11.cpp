/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "x11.hpp"
#include <cstdlib>
#include <memory>

namespace {
using GetInputFocusReplyPtr =
    std::unique_ptr<xcb_get_input_focus_reply_t, decltype(&std::free)>;
using QueryTreeReplyPtr = std::unique_ptr<xcb_query_tree_reply_t, decltype(&std::free)>;
} // namespace

xcb_window_t rootWindow(xcb_connection_t* conn) {
    xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(conn));
    if (screens.rem == 0)
        return XCB_WINDOW_NONE;
    return screens.data->root;
}

xcb_window_t parentWindow(xcb_connection_t* conn, xcb_window_t window) {
    const QueryTreeReplyPtr reply(xcb_query_tree_reply(conn, xcb_query_tree(conn, window), nullptr),
                                  &std::free);
    if (reply == nullptr)
        return XCB_WINDOW_NONE;
    return reply->parent;
}

xcb_window_t focusedWindow(xcb_connection_t* conn) {
    const GetInputFocusReplyPtr reply(
        xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), nullptr), &std::free);
    if (reply == nullptr)
        return XCB_WINDOW_NONE;
    const xcb_window_t focus = reply->focus;
    if (focus == XCB_WINDOW_NONE || focus == XCB_INPUT_FOCUS_POINTER_ROOT)
        return XCB_WINDOW_NONE;
    return focus;
}
