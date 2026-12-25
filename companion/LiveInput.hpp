// SPDX-License-Identifier: GPL-2.0-only
// What MayBi sends over stdin while a scene plays, next to property changes:
//   mouse X Y INSIDE BUTTONS
// X and Y are 0..1 of the picture from its top left corner, INSIDE is 1 while the pointer is over
// this display, BUTTONS adds up 1 left, 2 right, 4 middle.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>

struct MouseState {
    double x { 0.5 }, y { 0.5 };
    bool inside { false };
    uint32_t buttons { 0 };
};

// Moves replace each other, so a slow scene never falls behind the pointer. Button changes queue up,
// one per frame: a click shorter than a frame is still a click.
class MouseInput {
public:
    // False when the line is not a mouse line. A damaged one is dropped.
    bool Take(const std::string& line) {
        if (line.rfind("mouse ", 0) != 0) return false;
        MouseState next;
        int inside = 0;
        if (sscanf(line.c_str() + 6, "%lf %lf %d %u", &next.x, &next.y, &inside, &next.buttons) != 4 ||
            !std::isfinite(next.x) || !std::isfinite(next.y)) return true;
        next.x = std::clamp(next.x, 0.0, 1.0);
        next.y = std::clamp(next.y, 0.0, 1.0);
        next.inside = inside != 0;
        next.buttons &= 7;
        std::lock_guard guard(m_lock);
        if (m_states.back().buttons == next.buttons) m_states.back() = next;
        else if (m_states.size() < 32) m_states.push_back(next);
        else m_states.back() = next;
        return true;
    }
    MouseState NextFrame() {
        std::lock_guard guard(m_lock);
        if (m_states.size() > 1) m_states.pop_front();
        return m_states.front();
    }

private:
    std::mutex m_lock;
    std::deque<MouseState> m_states { MouseState {} };
};
