#pragma once

#include <cstdint>
#include <string>

namespace rmexe {

enum class UiLang : uint8_t {
    Zh = 0, // Simplified Chinese (JP ROM + Chinese translation overlay)
    Jp = 1, // Japanese (JP ROM original language)
    En = 2, // English (EN fan-translated ROM)
};

inline const char* ui_tr(UiLang lang, const char* zh, const char* jp, const char* en) {
    switch (lang) {
        case UiLang::Jp: return jp;
        case UiLang::En: return en;
        case UiLang::Zh:
        default:         return zh;
    }
}

inline std::string ui_tr_s(UiLang lang, const char* zh, const char* jp, const char* en) {
    return std::string(ui_tr(lang, zh, jp, en));
}

} // namespace rmexe
