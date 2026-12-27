/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "keymap.hpp"

#include <cstdlib>
#include <dlfcn.h>

namespace td {
std::string generateDefaultKeymap() {
    void* library = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr)
        return {};
    using NewContext = void* (*)(int);
    using NewKeymap = void* (*)(void*, const void*, int);
    using GetString = char* (*)(void*, int);
    using Unref = void (*)(void*);
    const auto contextNew = reinterpret_cast<NewContext>(dlsym(library, "xkb_context_new"));
    const auto keymapNew = reinterpret_cast<NewKeymap>(dlsym(library, "xkb_keymap_new_from_names"));
    const auto getString = reinterpret_cast<GetString>(dlsym(library, "xkb_keymap_get_as_string"));
    const auto keymapUnref = reinterpret_cast<Unref>(dlsym(library, "xkb_keymap_unref"));
    const auto contextUnref = reinterpret_cast<Unref>(dlsym(library, "xkb_context_unref"));
    if ((contextNew == nullptr) || (keymapNew == nullptr) || (getString == nullptr) ||
        (keymapUnref == nullptr) || (contextUnref == nullptr)) {
        dlclose(library);
        return {};
    }
    struct RuleNames {
        const char* rules;
        const char* model;
        const char* layout;
        const char* variant;
        const char* options;
    };
    const RuleNames names{
        .rules = std::getenv("XKB_DEFAULT_RULES"),
        .model = std::getenv("XKB_DEFAULT_MODEL"),
        .layout = std::getenv("XKB_DEFAULT_LAYOUT"),
        .variant = std::getenv("XKB_DEFAULT_VARIANT"),
        .options = std::getenv("XKB_DEFAULT_OPTIONS"),
    };
    std::string result;
    void* context = contextNew(0);
    if (context != nullptr) {
        void* keymap = keymapNew(context, &names, 0);
        if (keymap != nullptr) {
            char* text = getString(keymap, 1 /* XKB_KEYMAP_FORMAT_TEXT_V1 */);
            if (text != nullptr) {
                result.assign(text);
                std::free(text);
            }
            keymapUnref(keymap);
        }
        contextUnref(context);
    }
    dlclose(library);
    return result;
}

} // namespace td
