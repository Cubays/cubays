#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cubays/service_image.h>
#include "service_image_store.h"

namespace cucu::image {

namespace {

// UTF-8 -> a full path of a drive or a share (also of more than 260 characters); "" when it is neither.
std::wstring fullPath(const char* utf8)
{
    if (!utf8 || !*utf8) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, nullptr, 0);
    if (n <= 1 || n > 32000) return {};
    std::wstring w((size_t)n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, w.data(), n);
    std::replace(w.begin(), w.end(), L'/', L'\\');
    const bool drive = w.size() > 3 && ((w[0] | 32) >= L'a' && (w[0] | 32) <= L'z') && w[1] == L':' && w[2] == L'\\';
    const bool share = w.size() > 4 && w[0] == L'\\' && w[1] == L'\\' && w[2] != L'.' && w[2] != L'?' && w[2] != L'\\';
    if (w.compare(0, 4, L"\\\\?\\") == 0) return w;
    if (!drive && !share) return {};
    if (w.size() < MAX_PATH - 1) return w;
    std::wstring full(32768, L'\0');
    const DWORD got = GetFullPathNameW(w.c_str(), (DWORD)full.size(), full.data(), nullptr);
    if (!got || got >= full.size()) return {};
    full.resize(got);
    return drive ? L"\\\\?\\" + full : L"\\\\?\\UNC" + full.substr(1);
}

std::string fileName(const char* utf8)
{
    std::string s = utf8;
    const size_t cut = s.find_last_of("\\/");
    return cut == std::string::npos ? s : s.substr(cut + 1);
}

double nowMs()
{
    LARGE_INTEGER f{}, t{};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

} // namespace

// --- UI thread ----------------------------------------------------------------------------------------------------------

int Store::load(const std::string& owner, const char* utf8Path, uint32_t shownW, uint32_t shownH, uint64_t& id)
{
    id = 0;
    const uint64_t next = lastId_ + 1;
    try {
        const std::wstring path = fullPath(utf8Path);
        if (path.empty()) return CU_IMAGE_BAD_ARG;
        size_t held = 0;
        for (const auto& i : items_) held += i.second->owner == owner;
        if (held >= kMaxModPictures) return CU_IMAGE_LIMIT;
        if (!startWorker()) return CU_IMAGE_FAILED;
        auto item = std::make_shared<Item>();
        item->id = next;
        item->owner = owner;
        item->path = path;
        item->name = fileName(utf8Path);
        item->shownW = shownW;
        item->shownH = shownH;
        items_[next] = item;
        std::lock_guard<std::mutex> g(mx_);
        queue_.push_back(std::move(item));
    } catch (...) {                    // no memory: no picture either
        items_.erase(next);
        return CU_IMAGE_FAILED;
    }
    id = lastId_ = next;
    cv_.notify_one();
    return CU_IMAGE_OK;
}

const Item* Store::find(const std::string& owner, uint64_t id) const
{
    const auto it = items_.find(id);
    return it != items_.end() && it->second->owner == owner ? it->second.get() : nullptr;
}

bool Store::release(const std::string& owner, uint64_t id)
{
    const auto it = items_.find(id);
    if (it == items_.end() || it->second->owner != owner) return false;
    std::shared_ptr<Item> item = std::move(it->second);
    items_.erase(it);
    discard(std::move(item));
    return true;
}

std::vector<uint64_t> Store::dropOwner(const std::string& owner)
{
    std::vector<uint64_t> ids;
    for (const auto& i : items_) if (i.second->owner == owner) ids.push_back(i.first);
    for (uint64_t id : ids) release(owner, id);
    return ids;
}

std::vector<uint64_t> Store::dropAll()
{
    std::vector<uint64_t> ids;
    while (!items_.empty()) {
        const auto it = items_.begin();
        ids.push_back(it->first);
        release(std::string(it->second->owner), it->first);
    }
    return ids;
}

// The worker frees it: giving 500 MB back to Windows takes too long for the UI thread.
void Store::discard(std::shared_ptr<Item> item)
{
    item->cancel = true;
    {
        std::lock_guard<std::mutex> g(mx_);
        if (reading_ == item.get() && thread_) CancelSynchronousIo(thread_);   // a drive that does not answer
        const auto q = std::find(queue_.begin(), queue_.end(), item);
        if (q != queue_.end()) queue_.erase(q);
        item->next = std::move(trash_);
        trash_ = std::move(item);
    }
    cv_.notify_one();
}

bool Store::startWorker()
{
    if (thread_) return true;
    {
        std::lock_guard<std::mutex> g(mx_);
        if (stopping_) return false;
    }
    thread_ = CreateThread(nullptr, 0, &threadMain, this, 0, nullptr);
    if (!thread_) return false;
    SetThreadPriority(thread_, THREAD_PRIORITY_BELOW_NORMAL);
    return true;
}

bool Store::stop(DWORD ms)
{
    dropAll();
    {
        std::lock_guard<std::mutex> g(mx_);
        stopping_ = true;
    }
    cv_.notify_one();
    if (!thread_) return true;
    const ULONGLONG start = GetTickCount64();
    while (WaitForSingleObject(thread_, 20) != WAIT_OBJECT_0) {
        if (ms != INFINITE && GetTickCount64() - start >= ms) return false;
        std::lock_guard<std::mutex> g(mx_);
        if (reading_) CancelSynchronousIo(thread_);   // again: the first one may have come just before the file call
    }
    CloseHandle(thread_);
    thread_ = nullptr;
    return true;
}

uint64_t Store::reservedBytes(const std::string& owner)
{
    std::lock_guard<std::mutex> g(mx_);
    const auto it = used_.find(owner);
    return it == used_.end() ? 0 : it->second;
}

// --- worker -------------------------------------------------------------------------------------------------------------

DWORD WINAPI Store::threadMain(void* self)
{
    HMODULE pin = nullptr;             // this DLL stays until the thread has left it
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&threadMain), &pin);
    static_cast<Store*>(self)->run();
    if (pin) FreeLibraryAndExitThread(pin, 0);
    return 0;
}

void Store::run()
{
    for (;;) {
        std::shared_ptr<Item> job;
        {
            std::unique_lock<std::mutex> g(mx_);
            cv_.wait(g, [&] { return stopping_ || !queue_.empty() || trash_; });
            if (!trash_) {             // it goes first: what it frees counts for the next load
                if (stopping_) return;
                job = std::move(queue_.front());
                queue_.pop_front();
            }
        }
        if (job) work(*job);
        else emptyTrash();
    }
}

void Store::emptyTrash()
{
    std::shared_ptr<Item> t;
    {
        std::lock_guard<std::mutex> g(mx_);
        t.swap(trash_);
    }
    while (t) {
        unreserve(*t);
        std::shared_ptr<Item> next = std::move(t->next);
        t = std::move(next);
    }
}

// May `item`, the picture that is loading, take so much more?
bool Store::reserve(Item& item, uint64_t bytes)
{
    emptyTrash();                      // what was released since the load began does not count
    std::lock_guard<std::mutex> g(mx_);
    if (item.cancel) return false;
    const auto used = used_.try_emplace(item.owner).first;
    if (used->second + bytes > env_.modBytes) {
        if (!used->second) used_.erase(used);
        return false;
    }
    used->second += bytes;
    item.reserved += bytes;
    return true;
}

void Store::unreserve(Item& item)
{
    std::lock_guard<std::mutex> g(mx_);
    const auto it = used_.find(item.owner);
    if (it != used_.end() && (it->second -= item.reserved) == 0) used_.erase(it);
    item.reserved = 0;
}

// Whatever happens here ends with the picture READY or FAILED, or given up; the worker goes on with the next one.
void Store::work(Item& item) noexcept
{
    const double t0 = nowMs();
    Failure why;
    Picture pic;
    bool ok = false;
    try {
        std::vector<uint8_t> bytes;
        ReadEnv env;
        env.cancel = &item.cancel;
        env.webp = env_.webp;
        env.jpeg = env_.jpeg;
        env.shownW = item.shownW;
        env.shownH = item.shownH;
        env.reserve = [&](uint64_t need) { return reserve(item, need); };
        ok = readFile(item, bytes, why) && read(bytes.data(), bytes.size(), env, pic, why);
    } catch (...) {                    // bad_alloc; from here on nothing allocates but the line for the log
        ok = false;
        why = noMemory();
    }
    if (ok && !item.cancel) {          // from its peak to what stays
        std::lock_guard<std::mutex> g(mx_);
        used_.find(item.owner)->second -= item.reserved - pic.bytes;
        item.reserved = pic.bytes;
    } else unreserve(item);
    if (item.cancel || why.cancelled) return;    // given up: nobody asks for it any more

    char line[400], less[64] = "";
    if (pic.pw != pic.w || pic.ph != pic.h) snprintf(less, sizeof less, " kept as %u x %u", pic.pw, pic.ph);
    if (ok) snprintf(line, sizeof line, "[%s] image %llu '%s': %u x %u%s, %zu frame%s, %.1f MB, loaded in %.0f ms", item.owner.c_str(),
                     (unsigned long long)item.id, item.name.c_str(), pic.w, pic.h, less, pic.frames.size(),
                     pic.frames.size() == 1 ? "" : "s", (double)pic.bytes / 1048576.0, nowMs() - t0);
    else snprintf(line, sizeof line, "[%s] image %llu '%s' not loaded: %s", item.owner.c_str(), (unsigned long long)item.id,
                  item.name.c_str(), why.reason);
    item.pic = std::move(pic);
    item.why = why;
    item.state.store(ok ? CU_IMAGE_STATE_READY : CU_IMAGE_STATE_FAILED, std::memory_order_release);
    try {
        if (env_.log) env_.log(!ok, line);
    } catch (...) {}
}

bool Store::readFile(Item& item, std::vector<uint8_t>& bytes, Failure& why)
{
    auto reading = [&](bool on) {
        std::lock_guard<std::mutex> g(mx_);
        reading_ = on ? &item : nullptr;
    };
    auto failed = [&](int code, const char* fmt, unsigned long long v) {
        why = failure(code, fmt, v);
        why.cancelled = item.cancel;
        return false;
    };
    struct Scope {
        decltype(reading)& f;
        explicit Scope(decltype(reading)& g) : f(g) { f(true); }
        ~Scope() { f(false); }
    } scope(reading);
    if (item.cancel) { why.cancelled = true; return false; }   // discard() found nothing to stop yet
    struct File {
        HANDLE h;
        ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } file{ CreateFileW(item.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr) };
    if (file.h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return failed(CU_IMAGE_ERR_READ, "The file does not exist.", 0);
        return failed(CU_IMAGE_ERR_READ, "The file cannot be opened (Windows error %llu).", e);
    }
    LARGE_INTEGER size{};
    if (GetFileType(file.h) != FILE_TYPE_DISK || !GetFileSizeEx(file.h, &size)) return failed(CU_IMAGE_ERR_READ, "Not a file.", 0);
    if ((uint64_t)size.QuadPart > kMaxFileBytes)
        return failed(CU_IMAGE_ERR_TOO_LARGE, "The file is larger than %llu MB.", kMaxFileBytes >> 20);
    if (!reserve(item, (uint64_t)size.QuadPart)) { why = overModMemory(); return false; }
    bytes.resize((size_t)size.QuadPart);
    size_t at = 0;
    while (at < bytes.size()) {
        if (item.cancel) { why.cancelled = true; return false; }
        DWORD got = 0;
        if (!ReadFile(file.h, bytes.data() + at, (DWORD)std::min<size_t>(bytes.size() - at, 1 << 20), &got, nullptr))
            return failed(CU_IMAGE_ERR_READ, "The file cannot be read (Windows error %llu).", GetLastError());
        if (!got) break;               // it became shorter while it was read
        at += got;
    }
    bytes.resize(at);
    return true;
}

} // namespace cucu::image
