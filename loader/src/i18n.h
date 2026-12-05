#pragma once
#include <string>

// Unicode text in skin templates. Cubase keeps skin attribute text 8 bits per
// character (Latin-1), so anything outside ASCII cannot be written into a
// template directly. Cubase's own localized titles come from its translator
// (English key -> UTF-16 text); we hook that lookup and answer for our keys.
namespace cucu::i18n {

bool start();                                  // installs the translator hook; false = ASCII only
bool ready();                                  // hook installed: non-ASCII text can be shown
const char* uiLanguage();                      // "zh" or "en": the language Cubase shows ("en" while not ready)
std::string key(const std::string& utf8);      // stable ASCII key ("cubays:<hash>") for this text
// Looks up an English key in Cubase's own live Translator (all Cubase UI languages);
// returns englishKey unchanged when English, untranslated, or Translator is unavailable.
std::wstring cubaseTranslate(const wchar_t* englishKey);

} // namespace cucu::i18n
