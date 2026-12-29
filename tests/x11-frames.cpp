/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "wayland-observer.hpp"

#include <cassert>
#include <utility>

using Bytes = std::vector<unsigned char>;
using Frame = std::pair<unsigned char, std::size_t>;

namespace td {
struct ObserverProtocolTest {
    static void scanPromotion(std::span<const unsigned char> wire) {
        using Connection = EbpfWaylandObserver::Connection;

        const Connection provisional{};
        Connection scanned{};
        scanned.isX11            = true;
        scanned.keymapKnown      = true;
        scanned.keyboardObjectId = 17;
        assert(scanned.promoteToScannedX11(provisional));
        assert(scanned.isX11 && scanned.boundaryKnown);
        assert(!scanned.keymapKnown && scanned.keyboardObjectId == 0);
        int events = 0;
        assert(scanned.x11Frames.feed(wire, [&](auto) { ++events; }));
        assert(events == 2 && scanned.x11Frames.atBoundary());

        Connection consumed{};
        consumed.lastBytesNs = 42;
        Connection late{};
        late.isX11 = true;
        assert(late.promoteToScannedX11(consumed));
        assert(late.isX11 && !late.boundaryKnown && !late.atBoundary);
        assert(late.lastBytesNs == consumed.lastBytesNs);

        Connection lost{};
        lost.boundaryKnown = false;
        Connection retry{};
        retry.isX11 = true;
        assert(retry.promoteToScannedX11(lost));
        assert(!retry.boundaryKnown);

        Connection inconclusive{};
        assert(!inconclusive.promoteToScannedX11(scanned));
        assert(!inconclusive.promoteToScannedX11(provisional));
        assert(!late.promoteToScannedX11(scanned));
    }
};

} // namespace td

int main() {
    Bytes setup(40, 10);
    setup[0] = 1;
    setup[2] = 11;
    setup[3] = setup[4] = setup[5] = setup[7] = 0;
    setup[6] = 8;
    Bytes reply(88, 10);
    reply[0] = 1;
    reply[4] = 14;
    reply[5] = reply[6] = reply[7] = 0;
    Bytes focus(32, 0);
    focus[0] = 10;
    Bytes generic(48, 10);
    generic[0] = 35;
    generic[4] = 4;
    generic[5] = generic[6] = generic[7] = 0;
    Bytes error(32, 10);
    error[0] = 0;
    Bytes wire;
    for (const auto* data : {&setup, &reply, &focus, &generic, &error})
        wire.insert(wire.end(), data->begin(), data->end());

    const std::span<const unsigned char> input(wire);
    td::ObserverProtocolTest::scanPromotion(input);
    for (std::size_t split = 0; split <= input.size(); ++split) {
        td::X11Frames decoder;
        std::vector<Frame> frames;
        const auto event = [&](auto bytes) { frames.emplace_back(bytes[0], bytes.size()); };
        assert(decoder.feed(input.first(split), event));
        assert(decoder.feed(input.subspan(split), event));
        assert(decoder.atBoundary());
        assert((frames == std::vector<Frame>{{10, 32}, {35, 48}}));
    }

    td::X11Frames fragmented;
    std::vector<Frame> frames;
    const auto event = [&](auto bytes) { frames.emplace_back(bytes[0], bytes.size()); };
    for (std::size_t i = 0; i < input.size(); ++i)
        assert(fragmented.feed(input.subspan(i, 1), event));
    assert(fragmented.atBoundary());
    assert((frames == std::vector<Frame>{{10, 32}, {35, 48}}));

    td::X11Frames late;
    assert(!late.feed(reply, [](auto) { assert(false); }));
    assert(!late.feed(setup, [](auto) { assert(false); }));
    assert(!late.atBoundary());
}
