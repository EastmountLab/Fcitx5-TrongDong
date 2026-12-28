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
static std::string_view appId(const InputContext& ic, const Context& s) {
    if (!ic.program().empty())
        return ic.program();
#if TD_WITH_EBPF
    if (ic.frontendName() == "wayland_v2")
        return s.observedAppId;
#endif
    return {};
}

static TdFrame makeFrame(const InputContext& ic, bool explicitEcho, bool allowPrivate) {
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
    if (isPrivate(ic) && !allowPrivate)
        f.flags |= TD_SENSITIVE;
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

TdFrame frame(const InputContext& ic, bool explicitEcho) {
    return makeFrame(ic, explicitEcho, false);
}

TdFrame frame(const InputContext& ic, const Context& s, bool explicitEcho) {
    auto f = makeFrame(ic, explicitEcho, (privacyState(ic, s) & 4U) != 0U);
#if TD_WITH_EBPF
    if (f.app.len == 0U && ic.frontendName() == "wayland_v2") {
        s.observedAppId = EbpfClient::instance().focusedApp();
        f.app = bytes(s.observedAppId);
    }
#endif
    f.surrounding_revision = s.surroundingRevision;
    return f;
}

bool isPrivate(const InputContext& ic) {
    return ic.capabilityFlags().testAny(CapabilityFlag::PasswordOrSensitive);
}

uint8_t privacyState(const InputContext& ic, const Context& s) {
    const auto caps = ic.capabilityFlags();
    const uint8_t kind = (caps.test(CapabilityFlag::Password) ? 1U : 0U) |
                         (caps.test(CapabilityFlag::Sensitive) ? 2U : 0U);
    if (!kind)
        return 0;
#if TD_WITH_EBPF
    if (ic.program().empty() && ic.frontendName() == "wayland_v2")
        s.observedAppId = EbpfClient::instance().focusedApp();
#endif
    return td_allows_private_input(s.engine, bytes(appId(ic, s))) ? kind | 4U : kind;
}

bool canEdit(const InputContext& ic, const Context& s) {
    const auto privacy = privacyState(ic, s);
    return s.enabled && ic.hasFocus() && (!s.applying || s.applyingPrivacy == privacy) &&
           (privacy == 0U || (privacy & 4U) != 0U);
}

} // namespace td::frontend
