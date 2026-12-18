#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cucu::modtext {

// Translates known Cubays loader error strings from English to Simplified Chinese when `zh` is true.
// Logs and English UI keep the original English string unchanged.
std::string localizeModError(const std::string& en, bool zh);

// Lower Zone placeholder message shown while a tab's mod is unloaded, reloading or failed.
// Uses the mod's display name (falling back to "mod") and includes a localized error summary when present.
std::string formatZonePlaceholder(const std::string& displayName, const std::string& errorEn, bool zh);

// Inserts break opportunities (U+200B) in text containing CJK characters so Cubase's text-label-block
// wraps cleanly at CJK characters and CJK/Latin boundaries without breaking Latin words or kinsoku pairs.
// Pure non-CJK text is returned unchanged.
std::string prepareBlockText(const std::string& utf8);

// Case-folds UTF-8 text via Win32 Unicode folding (CharLowerBuffW) and normalizes full-width ASCII
// (U+FF01..U+FF5E -> U+0021..U+007E) for case-insensitive search.
std::wstring foldForSearch(const std::string& utf8);

// Splits a folded query on ASCII whitespace, NBSP (U+00A0), full-width space (U+3000) and ZWSP (U+200B).
std::vector<std::wstring> splitSearchTokens(const std::wstring& foldedQuery);

// True when every whitespace-delimited token of `query` appears in name, author, id or description.
bool searchMatches(const std::string& name, const std::string& author,
                   const std::string& id, const std::string& description,
                   const std::string& query);

// Formats the live count string shown beside the Settings > Mods search field ("shown / total").
std::string formatModCount(size_t shown, size_t total, bool filtered, bool zh);

} // namespace cucu::modtext
