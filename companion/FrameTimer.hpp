// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <windows.h>
#include <chrono>
#include <thread>

// An ordinary sleep ends on a clock tick, up to 15.6 ms late: fine for 30 FPS, a stutter at 60 and more.
// The high resolution timer is there since Windows 10 1803 and doesn't speed up the clock of the whole system.
class FrameTimer {
public:
    FrameTimer() : m_timer(CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* HIGH_RESOLUTION */, TIMER_ALL_ACCESS)) {}
    ~FrameTimer() { if (m_timer) CloseHandle(m_timer); }
    FrameTimer(const FrameTimer&) = delete;
    FrameTimer& operator=(const FrameTimer&) = delete;
    void WaitUntil(std::chrono::steady_clock::time_point when) const {
        const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(when - std::chrono::steady_clock::now()).count();
        if (left <= 0) return;
        LARGE_INTEGER due;
        due.QuadPart = -((left + 99) / 100);
        if (!m_timer || !SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE) ||
            WaitForSingleObject(m_timer, INFINITE) != WAIT_OBJECT_0)
            std::this_thread::sleep_until(when);
    }
private:
    HANDLE m_timer;
};
