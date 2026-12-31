#pragma once
// Pure parts of cubays.exp.commands: which rows of the Edit History are a command's, when it is over, the text of a name.
// No Cubase, no Windows calls: loader/selftest/service_commands_selftest.cpp.
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cucu::service::commands {

// Cubase keeps the names a user types as UTF-8 or as UTF-16, those of its own as ASCII; other 8-bit texts are in the code page.
inline bool isUtf8(std::string_view s)
{
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        if (!n || i + n > s.size()) return false;
        for (size_t k = 1; k < n; ++k)
            if (((unsigned char)s[i + k] & 0xC0) != 0x80) return false;
        i += n;
    }
    return true;
}

struct RowName {                                    // a row that is done
    const void* action = nullptr;                   // only compared
    std::string title;
    bool operator==(const RowName&) const = default;
};

// Both newest first. What lies on top of the row that was the newest before; without that one (undone, or fallen out at the end of
// a full history) every row that was not there. A row at the address of an old one is told by its title.
inline std::vector<RowName> rowsOnTop(const std::vector<RowName>& before, const std::vector<RowName>& now)
{
    std::vector<RowName> out;
    for (const RowName& r : now) {
        for (const RowName& b : before)
            if (b == r) return out;
        out.push_back(r);
    }
    return out;
}

struct Window {
    const void* id = nullptr;                       // only compared
    std::string title;
};
// The topmost one that was not there before; both from the top.
inline std::string openedSince(const std::vector<Window>& before, const std::vector<Window>& now)
{
    for (const Window& w : now) {
        bool known = false;
        for (const Window& b : before) known |= b.id == w.id;
        if (!known) return w.title;
    }
    return {};
}

// A command can go on after Cubase has given it back: a job that puts its result into the project later. So it is over when it
// has been quiet for a moment, and one that is known to make a row late has made it or had its time.
class Quiet {
public:
    static constexpr uint64_t kMs = 300;
    // `before`: the newest row before the command.
    void begin(uint64_t nowMs, const void* top, const void* before = nullptr, uint64_t firstRowMs = 0)
    {
        since_ = nowMs, top_ = top;
        before_ = before;
        until_ = nowMs + firstRowMs;
    }
    // `busy`: a dialog is open. `top`: the newest row, only compared.
    bool over(uint64_t nowMs, bool busy, const void* top)
    {
        if (busy || top != top_) since_ = nowMs, top_ = top;
        return !busy && nowMs - since_ >= kMs && (top_ != before_ || nowMs >= until_);
    }
private:
    uint64_t since_ = 0, until_ = 0;
    const void* top_ = nullptr;
    const void* before_ = nullptr;
};

} // namespace cucu::service::commands
