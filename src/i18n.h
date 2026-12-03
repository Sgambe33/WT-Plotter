#ifndef I18N_H
#define I18N_H

#include <string>

namespace i18n {
    inline constexpr const char *LANGUAGE_CODES[] = {"en", "ru", "fr"};
    inline constexpr const char *LANGUAGE_NAMES[] = {"English", "Русский", "Français"};
    void SetLanguage(const std::string &code);
    const char *Translate(const char *english);
}

// Marks a stored UI string for translation (collected by tools/extract_ui_strings.py); returns it
// unchanged, pass it through tr() when drawing.
constexpr const char *N_(const char *english) { return english; }
inline const char *tr(const char *english) { return i18n::Translate(english); }

#endif // I18N_H
