// Core service "cubays.exp.history" v1 (sdk/include/cubays/service_history.h): what the rows of the MixConsole History and of
// the Edit History say. The calls into Cubase: service_history_host.cpp. What differs from a point and how a row becomes items:
// service_history_logic.h.
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_internal.h"
#include "service_history_internal.h"
#include "service_logic.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::service::history {
namespace {

bool isHistory(int which) { return which == CU_HIST_MIXER || which == CU_HIST_EDIT; }

void unknownHistory(int which)
{
    static bool said[2] = {};                            // it is asked for again and again
    bool& once = said[which == CU_HIST_MIXER];
    if (!once)
        CU_LOGE("cubays.exp.history: the %s is not the object this build of Cubase should have; its rows are not read",
                which == CU_HIST_MIXER ? "MixConsole History" : "Edit History");
    once = true;
}

// A read of one history under one guard: `f(answer)` says what it found.
template <class F> int asking(const char* what, int which, F&& f)
{
    if (!onUiThread() || !isHistory(which)) return CU_HIST_BAD_ARG;
    int answer = CU_HIST_FAULT;
    const bool ok = arrange::guarded([&] {
        const Found found = f(answer);
        if (found == Found::NoProject) answer = CU_HIST_NO_PROJECT;
        else if (found == Found::Unknown) unknownHistory(which);
    });
    if (!ok) CU_LOGE("cubays.exp.history: Cubase faulted in %s", what);
    return ok ? answer : CU_HIST_FAULT;
}

// What `f(rows)` answers.
template <class F> int reading(const char* what, int which, F&& f)
{
    return asking(what, which, [&](int& answer) {
        std::vector<Listed> rows;
        const Found found = listRows(which, rows);
        if (found == Found::Rows) answer = f(rows);
        return found;
    });
}

// What `f(listed)` answers about one row of the Edit History.
template <class F> int readingEdit(const char* what, uint64_t row, F&& f)
{
    return asking(what, CU_HIST_EDIT, [&](int& answer) {
        const Listed* at = nullptr;
        const Found found = findEditRow(row, at);
        if (found == Found::Rows) answer = at ? f(*at) : CU_HIST_GONE;
        return found;
    });
}

const Listed* find(const std::vector<Listed>& rows, uint64_t row)
{
    for (const Listed& l : rows)
        if (l.row.row == row) return &l;
    return nullptr;
}

std::vector<Row> plain(const std::vector<Listed>& rows)
{
    std::vector<Row> out;
    for (const Listed& l : rows) out.push_back(l.row);
    return out;
}

// Count or fill: `make(i)` gives element `i` of `count`.
template <class T, class F> int fill(T* out, int cap, size_t minV1, size_t count, F&& make)
{
    if (!out || cap <= 0) return static_cast<int>(count);
    if (!abi::sizeOk(out, minV1)) return CU_HIST_BAD_ARG;
    const uint32_t stride = out->structSize;
    for (size_t i = 0; i < count && i < static_cast<size_t>(cap); ++i) {
        T* at = reinterpret_cast<T*>(reinterpret_cast<char*>(out) + i * stride);
        at->structSize = stride;
        abi::copyOut(at, make(i));
    }
    return static_cast<int>(count);
}

template <size_t N> void put(char (&dst)[N], const std::string& s) { abi::copyUtf8Z(dst, N, s); }

int svcPoint(int which, CuHistPoint* out)
{
    if (!abi::sizeOk(out, kPointV1)) return CU_HIST_BAD_ARG;
    return asking("point", which, [&](int& answer) {
        std::vector<Listed> rows;
        const Found found = listEnds(which, rows);
        if (found == Found::Rows) {
            abi::copyOut(out, pointOf(plain(rows), secondOfDayNow(), projectOf()));
            answer = CU_HIST_OK;
        }
        return found;
    });
}

int svcRows(int which, const CuHistPoint* since, CuHistRow* out, int cap)
{
    CuHistPoint point{};
    if (since && !abi::copyIn(since, kPointV1, point)) return CU_HIST_BAD_ARG;
    return reading("rows", which, [&](const std::vector<Listed>& listed) -> int {
        const std::vector<Row> rows = plain(listed);
        if (since && point.project != projectOf()) return CU_HIST_OTHER_PROJECT;
        std::vector<Changed> want;
        if (since) want = changedSince(rows, point);
        else for (size_t i = 0; i < rows.size(); ++i) want.push_back({ i, 0 });
        return fill(out, cap, kRowV1, want.size(), [&](size_t i) {
            const Row& r = rows[want[i].index];
            CuHistRow o{};
            o.flags = want[i].flags | (r.done ? CU_HIST_ROW_DONE : 0);
            o.row = r.row;
            o.state = r.state;
            o.secondOfDay = r.secondOfDay;
            o.parts = r.parts;
            put(o.titleUtf8, r.title);
            return o;
        });
    });
}

int svcMixChanges(uint64_t row, CuHistMixChange* out, int cap)
{
    return reading("mixChanges", CU_HIST_MIXER, [&](const std::vector<Listed>& rows) -> int {
        const Listed* at = find(rows, row);
        if (!at) return CU_HIST_GONE;
        const std::vector<Change> changes = mixChangesOf(rows, *at);
        return fill(out, cap, kMixChangeV1, changes.size(), [&](size_t i) {
            const Change& c = changes[i];
            CuHistMixChange o{};
            o.kind = c.kind;
            o.flags = c.flags;
            o.tag = c.tag;
            o.deviceId = c.device;
            o.channelId = c.channelId;
            o.track = c.track;
            o.oldNorm = c.oldNorm;
            o.newNorm = c.newNorm;
            put(o.channelUtf8, c.channel);
            put(o.deviceUtf8, c.deviceName);
            put(o.valueUtf8, c.value);
            put(o.oldTextUtf8, c.oldText);
            put(o.newTextUtf8, c.newText);
            return o;
        });
    });
}

int svcEditItems(uint64_t row, CuHistEditItem* out, int cap)
{
    return readingEdit("editItems", row, [&](const Listed& at) -> int {
        bool truncated = false;
        const std::vector<Item> items = editItemsOf(at, truncated);
        return fill(out, cap, kEditItemV1, items.size(), [&](size_t i) {
            const Step& s = items[i].step;
            CuHistEditItem o{};
            o.kind = s.kind;
            o.object = s.object;
            o.count = items[i].count;
            o.flags = s.flags | (truncated && i + 1 == items.size() ? CU_HIST_ITEM_TRUNCATED : 0);
            o.track = s.track;
            put(o.nameUtf8, s.name);
            put(o.oldNameUtf8, s.oldName);
            put(o.partUtf8, s.part);
            put(o.trackUtf8, s.trackName);
            put(o.fromTrackUtf8, s.fromTrack);
            return o;
        });
    });
}

int svcDescription(int which, uint64_t row, char* buf, int cap)
{
    if (buf && cap > 0) buf[0] = '\0';
    if (which == CU_HIST_EDIT) return readingEdit("description", row, [&](const Listed& at) { return abi::textOut(descriptionOf(at.action), buf, cap); });
    return reading("description", which, [&](const std::vector<Listed>& rows) -> int {
        const Listed* at = find(rows, row);
        return at ? abi::textOut(descriptionOf(at->action), buf, cap) : CU_HIST_GONE;
    });
}

const CuHistoryApi kTable = {
    CU_HISTORY_API_VERSION, static_cast<uint32_t>(sizeof(CuHistoryApi)), 0, 0,
    svcPoint, svcRows, svcMixChanges, svcEditItems, svcDescription,
};

const void* initHistory(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    const bool ok = arrange::resolveHost(why) && plugins_internal::resolveSharedPrereqs(why) && mixer_internal::resolve(why) && resolveHost(why);
    return ok ? &kTable : nullptr;
}

} // namespace
} // namespace cucu::service::history

namespace cucu::service {

extern const Desc kHistoryService = {
    CU_SVC_HISTORY_NAME, CU_HISTORY_API_VERSION, true, history::initHistory, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
