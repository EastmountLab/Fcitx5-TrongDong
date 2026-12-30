/* SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "delivery_bridge.h"
#if TD_WITH_EBPF
#include "frontend/transport.hpp"
#endif
#if TD_WITH_UINPUT
#include "uinput/standalone.hpp"
#endif
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
struct TdDeliveryBridge {
#if TD_WITH_UINPUT
    std::unique_ptr<td::uinput::StandaloneClient> uinput;
#endif
};
static bool decode(std::string_view s, std::u32string& out) {
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0;
        size_t n = 0;
        if (c < 0x80) {
            cp = c;
            n = 1;
        } else if (c >= 0xc2 && c <= 0xdf) {
            cp = c & 0x1f;
            n = 2;
        } else if (c >= 0xe0 && c <= 0xef) {
            cp = c & 0x0f;
            n = 3;
        } else if (c >= 0xf0 && c <= 0xf4) {
            cp = c & 0x07;
            n = 4;
        } else
            return false;
        if (i + n > s.size())
            return false;
        for (size_t j = 1; j < n; ++j) {
            const unsigned char d = static_cast<unsigned char>(s[i + j]);
            if ((d & 0xc0) != 0x80)
                return false;
            cp = (cp << 6) | (d & 0x3f);
        }
        if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) ||
            cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return false;
        out.push_back(static_cast<char32_t>(cp));
        i += n;
    }
    return true;
}
TdDeliveryBridge* td_delivery_bridge_new(void) { return new TdDeliveryBridge; }
void td_delivery_bridge_free(TdDeliveryBridge* b) { delete b; }
void td_delivery_bridge_start(TdDeliveryBridge*) {
#if TD_WITH_EBPF
    td::frontend::EbpfTransport::instance().start();
#endif
}
void td_delivery_bridge_set_active(TdDeliveryBridge*, int active) {
#if TD_WITH_EBPF
    td::frontend::EbpfTransport::instance().setActive(active != 0);
#else
    (void)active;
#endif
}
uint64_t td_delivery_bridge_focus_generation(TdDeliveryBridge*) {
#if TD_WITH_EBPF
    return td::frontend::EbpfTransport::instance().focusGeneration();
#else
    return 0;
#endif
}
uint64_t td_delivery_bridge_next_request(TdDeliveryBridge*) {
#if TD_WITH_EBPF
    return td::frontend::EbpfTransport::instance().nextRequestId();
#else
    return 0;
#endif
}
int td_delivery_bridge_submit_ebpf(TdDeliveryBridge*, uint64_t request, uint32_t erase,
                                   const char* text, size_t len, TdDeliveryDone done, void* user,
                                   uint64_t focus_generation) {
#if TD_WITH_EBPF
    std::u32string scalars;
    if (!decode({text, len}, scalars))
        return 0;
    return td::frontend::EbpfTransport::instance().submit(
        request, erase, std::move(scalars), [done, user](int result) { done(user, result); },
        focus_generation);
#else
    (void)request;
    (void)erase;
    (void)text;
    (void)len;
    (void)done;
    (void)user;
    (void)focus_generation;
    return 0;
#endif
}
void td_delivery_bridge_cancel(TdDeliveryBridge*, uint64_t request) {
#if TD_WITH_EBPF
    td::frontend::EbpfTransport::instance().cancel(request);
#else
    (void)request;
#endif
}
void td_delivery_bridge_set_codec_policy(TdDeliveryBridge*, uint8_t default_codec) {
#if TD_WITH_EBPF
    td::frontend::EbpfTransport::instance().setKeymapPolicy(TD_EBPF_KEYMAP_AUTO, default_codec, {});
#else
    (void)default_codec;
#endif
}
int td_delivery_bridge_submit_uinput(TdDeliveryBridge* b, uint32_t erase, const char* text,
                                     size_t len, uint8_t codec) {
#if TD_WITH_UINPUT
    if (!b->uinput)
        b->uinput = std::make_unique<td::uinput::StandaloneClient>();
    std::u32string scalars;
    if (!decode({text, len}, scalars))
        return 0;
    std::vector<uint16_t> echo;
    return b->uinput->submit(erase, scalars, echo, static_cast<td::Codec>(codec)) ==
           td::uinput::Result::Success;
#else
    (void)b;
    (void)erase;
    (void)text;
    (void)len;
    (void)codec;
    return 0;
#endif
}
