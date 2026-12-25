/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "word_file.hpp"
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace td {
namespace {
using std::string_view;
struct Fd {
    int value;
    ~Fd() {
        if (value >= 0)
            ::close(value);
    }
};
} // namespace
std::string readWordFile(const std::string& path, const char* kind) {
    if (path.empty() || path.front() != '/') {
        throw std::invalid_argument(std::string(kind) + " path must be absolute");
    }
    const Fd fd{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
    struct stat info{};
    if (fd.value < 0 || ::fstat(fd.value, &info) != 0 || !S_ISREG(info.st_mode)) {
        throw std::invalid_argument(std::string(kind) + " must be a readable regular file");
    }
    std::string result;
    std::array<char, 8192> chunk{};
    for (;;) {
        const auto bytes = ::read(fd.value, chunk.data(), chunk.size());
        if (bytes < 0 && errno == EINTR) {
            continue;
        }
        if (bytes < 0) {
            throw std::runtime_error(std::string(kind) + " read failed");
        }
        if (bytes == 0) {
            break;
        }
        if (result.size() + static_cast<size_t>(bytes) > maxConfig) {
            throw std::invalid_argument(std::string(kind) + " exceeds 4 MiB");
        }
        result.append(chunk.data(), static_cast<size_t>(bytes));
    }
    return result;
}
void exportLexicon(const std::string& path, string_view text) {
    if (path.empty() || path.front() != '/') {
        throw std::invalid_argument("Export path must be absolute");
    }
    const Fd fd{::open(path.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, 0600)};
    if (fd.value < 0) {
        throw std::runtime_error(
            "Cannot create lexicon export (existing files are not overwritten)");
    }
    bool ok = true;
    while (!text.empty()) {
        const auto bytes = ::write(fd.value, text.data(), text.size());
        if (bytes < 0 && errno == EINTR) {
            continue;
        }
        if (bytes <= 0) {
            ok = false;
            break;
        }
        text.remove_prefix(static_cast<size_t>(bytes));
    }
    if (!ok || ::fsync(fd.value) != 0) {
        ::unlink(path.c_str());
        throw std::runtime_error("Lexicon export failed");
    }
}

} // namespace td
