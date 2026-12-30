/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#if TD_WITH_EBPF
#include "ebpf/client.hpp"
#include <optional>
#include <utility>

namespace td::frontend {

// Frontends use this narrow lifecycle surface instead of depending on the
// EbpfClient singleton's IPC details. Completion is delivered by the client's
// existing completion thread; adapters must dispatch to their own UI loop.
class EbpfTransport final {
  public:
    using Completion = EbpfClient::Completion;

    static EbpfTransport& instance() {
        static EbpfTransport transport;
        return transport;
    }

    bool available() { return client_.available(); }
    void start() { client_.start(); }
    void setActive(bool active) { client_.setActive(active); }
    void setKeymapPolicy(uint32_t defaultMode, uint32_t defaultCodec,
                         const std::vector<AppKeymapPolicy>& apps) {
        client_.setKeymapPolicy(defaultMode, defaultCodec, apps);
    }
    uint64_t focusGeneration() { return client_.focusGeneration(); }
    uint64_t nextRequestId() { return client_.nextRequestId(); }
    bool submit(uint64_t request, size_t erase, std::u32string text, Completion done,
                std::optional<uint64_t> expectedFocus = std::nullopt) {
        return client_.emitAsync(request, erase, std::move(text), std::move(done), 0U,
                                 expectedFocus);
    }
    void cancel(uint64_t request) {
        if (request)
            client_.cancel(request);
    }

  private:
    EbpfTransport() = default;
    EbpfClient& client_ = EbpfClient::instance();
};

} // namespace td::frontend
#endif
