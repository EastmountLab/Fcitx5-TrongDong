/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <string>
#include <string_view>

namespace td::ui {
enum class Language { System, En, Vi };
Language resolve(Language);
std::string translate(Language, std::string_view);

Language schemaLanguage();
class SchemaLanguageScope {
  public:
    explicit SchemaLanguageScope(Language);
    ~SchemaLanguageScope();
    SchemaLanguageScope(const SchemaLanguageScope&) = delete;
    SchemaLanguageScope& operator=(const SchemaLanguageScope&) = delete;

  private:
    Language previous_;
};
} // namespace td::ui
