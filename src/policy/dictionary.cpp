// SPDX-License-Identifier: GPL-3.0-or-later
#include "dictionary.hpp"
#include <stdexcept>
#include <utility>

namespace td {
Dictionary::Dictionary(std::string bytes) : text(std::move(bytes)) {
    // The entry views borrow the immutable text owned by this Dictionary.
    const auto required = bronzecore_dictionary_load(text.data(), text.size(), nullptr, 0);
    if (required.status == BRONZECORE_DICTIONARY_OK && !required.count)
        return;
    if (required.status != BRONZECORE_DICTIONARY_NO_SPACE || !required.required)
        throw std::invalid_argument("Dictionary must contain valid UTF-8 entries");
    entries.resize(required.required);
    const auto result =
        bronzecore_dictionary_load(text.data(), text.size(), entries.data(), entries.size());
    if (result.status != BRONZECORE_DICTIONARY_OK)
        throw std::invalid_argument("Invalid dictionary entries");
    index = {entries.data(), result.count};
}

} // namespace td
