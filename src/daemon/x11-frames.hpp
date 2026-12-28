/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace td {

class X11Frames {
  public:
    bool atBoundary() const { return valid_ && !setup_ && used_ == 0 && remaining_ == 0; }

    template <typename Event>
    bool feed(std::span<const unsigned char> input, Event event) {
        while (valid_ && !input.empty()) {
            if (remaining_ != 0) {
                const auto count = std::min<std::uint64_t>(remaining_, input.size());
                const auto part = input.first(static_cast<std::size_t>(count));
                if (!frame_.empty())
                    frame_.insert(frame_.end(), part.begin(), part.end());
                input = input.subspan(part.size());
                remaining_ -= count;
                if (remaining_ == 0 && !frame_.empty()) {
                    event(std::span<const unsigned char>(frame_));
                    frame_.clear();
                }
                continue;
            }

            const std::size_t headerSize = setup_ ? 8 : header_.size();
            const auto count = std::min(headerSize - used_, input.size());
            std::copy_n(input.begin(), count, header_.begin() + used_);
            input = input.subspan(count);
            used_ += count;
            if (used_ != headerSize)
                continue;
            used_ = 0;

            if (setup_) {
                // Require the success setup packet at the start of capture.
                // An unaligned capture must not be guessed from its payload.
                const auto words = number(6, 2);
                if (header_[0] != 1 || number(2, 2) != 11 || number(4, 2) != 0 || words < 8) {
                    valid_ = false;
                    continue;
                }
                setup_ = false;
                remaining_ = words * 4ULL;
                continue;
            }

            const auto type = header_[0] & 0x7fU;
            const bool reply = header_[0] == 1;
            const auto words = (reply || type == 35) ? number(4, 4) : 0;
            remaining_ = words * 4ULL;
            if (!reply && type != 0 && words <= 1024) {
                if (remaining_ == 0)
                    event(std::span<const unsigned char>(header_));
                else
                    frame_.assign(header_.begin(), header_.end());
            }
        }
        return valid_;
    }

  private:
    // The native Linux parser handles little-endian X11 clients.
    std::uint32_t number(std::size_t offset, std::size_t size) const {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < size; ++i)
            value |= static_cast<std::uint32_t>(header_[offset + i]) << (8 * i);
        return value;
    }

    std::array<unsigned char, 32> header_{};
    std::vector<unsigned char> frame_;
    std::uint64_t remaining_ = 0;
    std::size_t used_ = 0;
    bool setup_ = true;
    bool valid_ = true;
};

} // namespace td
