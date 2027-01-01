// SPDX-License-Identifier: GPL-2.0-only
// 60 frames a second for two seconds, paced by the ordinary sleep and by FrameTimer.
#define NOMINMAX
#include "FrameTimer.hpp"
#include <algorithm>
#include <cstdio>
#include <vector>

template<class Wait> double LateMs(const char* name, Wait wait) {
    using Clock = std::chrono::steady_clock;
    const auto period = std::chrono::nanoseconds(1'000'000'000 / 60);
    std::vector<double> late;
    const auto started = Clock::now();
    auto deadline = started;
    for (int n = 0; n < 120; ++n) {
        deadline = std::max(deadline + period, Clock::now());
        wait(deadline);
        late.push_back(std::chrono::duration<double, std::milli>(Clock::now() - deadline).count());
    }
    const double fps = 120 / std::chrono::duration<double>(Clock::now() - started).count();
    std::sort(late.begin(), late.end());
    std::printf("%s: %.1f frames a second, late by %.2f ms as a rule, %.2f ms at worst\n",
                name, fps, late[60], late.back());
    return late[60];
}

int main() {
    LateMs("ordinary sleep", [](auto when) { std::this_thread::sleep_until(when); });
    const FrameTimer timer;
    const double late = LateMs("frame timer", [&](auto when) { timer.WaitUntil(when); });
    // A busy machine may delay a few frames; the usual one has to be on time.
    return late < 2.0 ? 0 : 1;
}
