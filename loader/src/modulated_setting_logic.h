#pragma once
// Pure part of modulated_setting.cpp. No Cubase, no Windows calls: the core selftest runs it offline.
#include <atomic>
#include <intrin.h>

namespace cucu::modulated_setting {

// Lets one thread at a time through, audio threads among them: the wait is bounded, for a thread that was put to sleep inside.
class OneAtATime {
public:
    explicit OneAtATime(int mostSpins) : mostSpins_(mostSpins) {}

    template <class F> auto run(F&& f)
    {
        const bool mine = enter();
        const auto r = f();
        if (mine) busy_.clear(std::memory_order_release);
        return r;
    }

private:
    bool enter()
    {
        for (int i = 0; i < mostSpins_; ++i) {
            if (!busy_.test_and_set(std::memory_order_acquire)) return true;
            _mm_pause();
        }
        return false;
    }

    const int mostSpins_;
    std::atomic_flag busy_;
};

} // namespace cucu::modulated_setting
