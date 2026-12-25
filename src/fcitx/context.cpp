/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "context.hpp"
#if TD_WITH_EBPF
#include "ebpf/client.hpp"
#endif
#include <fcitx/inputcontext.h>

namespace td::frontend {
using namespace fcitx;

Context::~Context() {
#if TD_WITH_EBPF
    if (ebpfRequestId != 0) {
        td::EbpfClient::instance().cancel(ebpfRequestId);
        ebpfRequestId = 0;
    }
#endif
}
static TdBytes bytes(std::string_view s) { return {s.data(), s.size()}; }
std::string copy(TdBytes s) { return s.len ? std::string(s.data, s.len) : std::string{}; }
TdFrame frame(const InputContext& ic, bool explicitEcho) {
    TdFrame f{};
    f.app = bytes(ic.program());
    if (ic.frontendName() == "androidfrontend")
        f.flags |= TD_ANDROID_EDITOR;
    if (ic.frontendName() == "dbus")
        f.flags |= TD_DELETE_SELECTION;
    if (ic.frontendName() != "wayland_v2") {
        f.flags |= TD_SERIAL_ECHO;
    }
    const auto caps = ic.capabilityFlags();
    if (caps.test(CapabilityFlag::CommitStringWithCursor))
        f.flags |= TD_COMMIT_CURSOR;
    if (ic.hasFocus()) {
        f.flags |= TD_FOCUS;
    }
    if (caps.testAny(CapabilityFlag::PasswordOrSensitive)) {
        f.flags |= TD_SENSITIVE;
    }
    if (ic.isPreeditEnabled() && caps.test(CapabilityFlag::Preedit)) {
        f.flags |= TD_PREEDIT;
    }
    const auto& sur = ic.surroundingText();
    if (!(f.flags & TD_SENSITIVE) && sur.isValid() &&
        (explicitEcho || caps.test(CapabilityFlag::SurroundingText))) {
        f.flags |= TD_SURROUNDING;
        f.surrounding = bytes(sur.text());
        f.cursor = sur.cursor();
        f.anchor = sur.anchor();
    }
    return f;
}

TdFrame frame(const InputContext& ic, const Context& s, bool explicitEcho) {
    auto f = frame(ic, explicitEcho);
#if TD_WITH_EBPF
    if (f.app.len == 0U && ic.frontendName() == "wayland_v2") {
        s.observedAppId = EbpfClient::instance().focusedApp();
        f.app = bytes(s.observedAppId);
    }
#endif
    f.surrounding_revision = s.surroundingRevision;
    return f;
}

bool canEdit(const InputContext& ic, const Context& s) {
    return s.enabled && ic.hasFocus() &&
           !ic.capabilityFlags().testAny(CapabilityFlag::PasswordOrSensitive);
}

} // namespace td::frontend
