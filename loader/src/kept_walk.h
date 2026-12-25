// The track lists of the project and its channels by bus, kept while a mod reads many things in a row: readTogether of
// cubays.exp.arrange. Every service finds the track of a handle or of a channel by such a list. UI thread.
#pragma once
#include <cstdint>
#include <vector>

namespace cucu::kept {

// Runs `fn` with the lists kept. One call can be inside another: the outermost counts. A fault in `fn` goes on to the caller.
void together(void (*fn)(void*), void* ctx);

// A list may be another one from here on, and what it names may be gone. Nothing is kept any more until `fn` returns: whoever
// changes the project may read a list before and after the change. A message to a window of this thread does this by itself.
void end();

uint64_t now();         // which `together` keeps lists, 0 = none does

template <class T> class List {
public:
    // The list of `of` (a project), when it was read since `together` began.
    bool get(const void* of, std::vector<T>& out) const
    {
        if (!since_ || since_ != now() || of != of_) return false;
        out = list_;
        return true;
    }
    void put(const void* of, const std::vector<T>& list)
    {
        if (!now()) return;
        since_ = now();
        of_ = of;
        list_ = list;
    }

private:
    uint64_t       since_ = 0;
    const void*    of_ = nullptr;
    std::vector<T> list_;
};

} // namespace cucu::kept
