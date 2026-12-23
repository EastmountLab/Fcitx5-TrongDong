// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ui/language.hpp"
#include <fcitx-config/configuration.h>
#include <utility>

namespace td::config {
template <typename Base> class LocalizedOption : public Base {
    using Parameters = typename Base::OptionParametersType;
    using Value = typename Base::value_type;
    using Constraint = typename Base::constrain_type;
    using Marshaller = decltype(Parameters::marshaller);
    using Annotation = decltype(Parameters::annotation);

  public:
    LocalizedOption(fcitx::Configuration* parent, std::string path, std::string description,
                    const Value& value = Value{}, Constraint constrain = Constraint{},
                    Marshaller marshaller = Marshaller{}, Annotation annotation = Annotation{})
        : Base(parent, std::move(path), std::move(description), value, std::move(constrain),
               std::move(marshaller), std::move(annotation)) {}

    void dumpDescription(fcitx::RawConfig& config) const override {
        Base::dumpDescription(config);
        for (const auto* key : {"Description", "Tooltip"}) {
            if (const auto* value = config.valueByPath(key))
                config.setValueByPath(key, ui::translate(language_, *value));
        }
        for (unsigned index = 0;; ++index) {
            const auto suffix = std::to_string(index);
            const auto* value = config.valueByPath("Enum/" + suffix);
            if (!value)
                break;
            const auto label = ui::translate(language_, *value);
            if (label != *value)
                config.setValueByPath("EnumI18n/" + suffix, label);
        }
    }

    std::unique_ptr<fcitx::Configuration> subConfigSkeleton() const override {
        const ui::SchemaLanguageScope scope(language_);
        return Base::subConfigSkeleton();
    }

  private:
    ui::Language language_ = ui::schemaLanguage();
};

template <typename T> using Option = LocalizedOption<fcitx::Option<T>>;
template <typename T, typename Annotation>
using OptionWithAnnotation = LocalizedOption<fcitx::OptionWithAnnotation<T, Annotation>>;
using KeyListOption = LocalizedOption<fcitx::KeyListOption>;

struct EnumTooltip : fcitx::EnumAnnotation {
    explicit EnumTooltip(std::string text = {}) : tooltip(std::move(text)) {}
    void dumpDescription(fcitx::RawConfig& config) const {
        fcitx::EnumAnnotation::dumpDescription(config);
        fcitx::ToolTipAnnotation(tooltip).dumpDescription(config);
    }
    std::string tooltip;
};
template <typename T> using TooltipEnum = OptionWithAnnotation<T, EnumTooltip>;
template <typename T> using TooltipOption = OptionWithAnnotation<T, fcitx::ToolTipAnnotation>;
} // namespace td::config
