#pragma once
// Changelog viewer: the pure part (no Cubase, no network), checked offline by build/cubays-update-selftest.exe.
// , "Addendum 2026-12-15: changelog viewer". A component ships its
// CHANGELOG.md / CHANGELOG.zh-CN.md (Keep a Changelog headings: "## 1.2.3 - date", "### Added", "- entry"); the Mods page
// shows it as headings and short lines drawn with Cubase's own text controls. The core turns the Markdown into a small
// line format (below) so that the settings UI module needs no Markdown code of its own.
#include <string>
#include <string_view>
#include <vector>

namespace cucu::changelog {

// The view text: one line per row of the viewer, "<kind><text>\n".
//   'V'  heading of an installed version        'N'  heading of a version that is not installed (an update)
//   'G'  group ("Added", "Fixed", ...)          'I'  one entry                      'T'  free text
// Inline Markdown is already gone from the text (bold, code, links); a line never contains '\n'.
constexpr char kInstalled = 'V', kNotInstalled = 'N', kGroup = 'G', kItem = 'I', kText = 'T';

// A cap on what one viewer shows (bytes of view text): whole sections only, newest first, at least the first.
constexpr size_t kViewMax = 96 * 1024;

// The installed history followed by nothing, with the sections of an update on top:
//   `local`            the installed CHANGELOG file's text (empty: none was shipped); sections of versions above
//                      `installedVersion` are left out (a file ahead of the running version describes what is not running;
//                      an installed pre-release keeps the section of the version it leads to until `latestVersion` is that),
//                      "Unreleased" and headings that are no version are left out; with an empty / unrankable
//                      `installedVersion` every version section is kept.
//   `remoteNotes`      the changelog sections between installed and latest (update.h Found::notes), or a release body;
//                      its sections are the "not installed" ones, newest first as given. A version that `local` already
//                      has is not shown twice. Text with no version heading at all is shown as one section named
//                      `latestVersion`.
//   `latestVersion`    the newest release; with an empty `remoteNotes` it still gets a heading (nothing under it).
//                      Empty = no update.
std::string viewText(std::string_view local, const std::string& installedVersion, std::string_view remoteNotes,
                     const std::string& latestVersion);

// Inline Markdown of one line to plain text: "**x**", "__x__", "`x`", "[x](url)" -> "x", a whole line in "_x_" / "*x*"
// loses the marks. Escapes "\_" stay as the character.
std::string plainText(std::string_view markdown);

} // namespace cucu::changelog
