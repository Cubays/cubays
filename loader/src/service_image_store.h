#pragma once
// The pictures of "cubays.exp.image" (service_image.cpp): who owns which, and the worker thread that reads, decodes and
// frees them. No Cubase and no Direct2D; exercised by loader/selftest/service_image_selftest.cpp.
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "service_image_logic.h"

namespace cucu::image {

struct Item {
    uint64_t id = 0;
    std::string owner;                 // mod id
    std::wstring path;
    std::string name;                  // the file name, for the log
    uint32_t shownW = 0, shownH = 0;   // ReadEnv
    std::atomic<bool> cancel{ false };
    // Written by the worker, then published by `state` (release / acquire); read-only from then on.
    std::atomic<int> state{ 0 };       // CuImageState
    Failure why;
    Picture pic;
    uint64_t reserved = 0;             // counted against its mod's limit (Store::mx_)
    std::shared_ptr<Item> next;        // in Store::trash_
};

// UI thread, except the worker's own part. One worker: loads run one after the other, in the order asked for.
class Store {
public:
    struct Env {
        WebpFn webp = nullptr;
        JpegFn jpeg = nullptr;
        void (*log)(bool warn, const std::string& line) = nullptr;   // any thread
        uint64_t modBytes = kMaxModBytes;                            // the selftest lowers it
    };
    explicit Store(const Env& env) : env_(env) {}
    ~Store() { stop(INFINITE); }

    // CuImageResult. The path is checked for its form only: a full path of a drive or a share.
    int load(const std::string& owner, const char* utf8Path, uint32_t shownW, uint32_t shownH, uint64_t& id);
    // The picture when `owner` holds it, else null. The pointer is good until release / dropOwner / stop.
    const Item* find(const std::string& owner, uint64_t id) const;
    bool release(const std::string& owner, uint64_t id);
    std::vector<uint64_t> dropOwner(const std::string& owner);       // what it held
    std::vector<uint64_t> dropAll();
    // Gives up what runs and ends the worker. False: it did not end within `ms` (a drive that does not answer); it
    // then ends by itself and touches this Store until it does, so the Store must not be destroyed.
    bool stop(DWORD ms);
    uint64_t reservedBytes(const std::string& owner);

private:
    static DWORD WINAPI threadMain(void* self);
    void run();
    void work(Item& item) noexcept;
    bool reserve(Item& item, uint64_t bytes);
    void emptyTrash();
    bool readFile(Item& item, std::vector<uint8_t>& bytes, Failure& why);
    bool startWorker();
    void discard(std::shared_ptr<Item> item);
    void unreserve(Item& item);

    Env env_;
    std::map<uint64_t, std::shared_ptr<Item>> items_;                // UI thread
    uint64_t lastId_ = 0;
    HANDLE thread_ = nullptr;

    std::mutex mx_;                                                  // everything below
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Item>> queue_;
    std::shared_ptr<Item> trash_;                                    // a list (Item::next), freed by the worker: a loop may hold 500 MB
    std::map<std::string, uint64_t> used_;
    Item* reading_ = nullptr;                                        // the worker is inside a file call for it
    bool stopping_ = false;
};

} // namespace cucu::image
