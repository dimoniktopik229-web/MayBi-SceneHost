// SPDX-License-Identifier: GPL-2.0-only
// What MayBi sends over stdin while a scene plays, next to property changes:
//   mouse X Y INSIDE BUTTONS
// X and Y are 0..1 of the picture from its top left corner, INSIDE is 1 while the pointer is over
// this display, BUTTONS adds up 1 left, 2 right, 4 middle.
//   audio BASE64          what the computer plays: 48 kHz stereo, 16 bit little endian
//   media {JSON}          state (playing, paused, stopped), title, artist, album, albumArtist
//   cover W H BASE64      the album cover, BGRA rows from the top, 256x256 at most
//   cover none
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

// Decodes from "at" to the end of the line; empty when a character is wrong.
inline std::vector<uint8_t> DecodeBase64(const std::string& line, size_t at) {
    std::vector<uint8_t> bytes;
    bytes.reserve((line.size() - at) * 3 / 4);
    uint32_t bits = 0;
    int count = 0;
    for (; at < line.size() && line[at] != '=' && line[at] != '\r'; ++at) {
        const char c = line[at];
        const int value = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 :
            c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (value < 0) return {};
        bits = bits << 6 | static_cast<uint32_t>(value);
        if ((count += 6) >= 8) bytes.push_back(static_cast<uint8_t>(bits >> (count -= 8)));
    }
    return bytes;
}

struct Cover {
    uint32_t width { 0 }, height { 0 }; // 0: the song has no cover
    std::vector<uint8_t> bgra;
};

class MusicInput {
public:
    static constexpr size_t kWindowFrames = 4096; // what the engine's spectrum looks at

    // False when the line is not about music. A damaged one is dropped.
    bool Take(const std::string& line) {
        if (line.rfind("audio ", 0) == 0) {
            const auto bytes = DecodeBase64(line, 6);
            std::lock_guard guard(m_lock);
            // Whole stereo frames only, so left and right never swap.
            for (size_t at = 0; at + 2 <= bytes.size() / 4 * 4; at += 2) {
                m_samples[m_next] = static_cast<int16_t>(bytes[at] | bytes[at + 1] << 8) / 32768.0f;
                m_next = (m_next + 1) % m_samples.size();
            }
            if (bytes.size() >= 4) m_heard = std::chrono::steady_clock::now();
            return true;
        }
        if (line.rfind("media ", 0) == 0) {
            std::lock_guard guard(m_lock);
            m_media = line.substr(6);
            return true;
        }
        if (line.rfind("cover ", 0) == 0) {
            Cover cover;
            int data = 0;
            if (sscanf(line.c_str() + 6, "%u %u %n", &cover.width, &cover.height, &data) == 2 && data > 0) {
                if (cover.width == 0 || cover.height == 0 || cover.width > 256 || cover.height > 256) return true;
                cover.bgra = DecodeBase64(line, 6 + static_cast<size_t>(data));
                if (cover.bgra.size() != size_t(cover.width) * cover.height * 4) return true;
            } else if (line.compare(6, 4, "none") != 0) return true;
            std::lock_guard guard(m_lock);
            m_cover = std::move(cover);
            return true;
        }
        return false;
    }

    // The last 4096 stereo frames, oldest first; false when nothing has come for a while.
    bool Window(float* samples) {
        std::lock_guard guard(m_lock);
        if (std::chrono::steady_clock::now() - m_heard > std::chrono::milliseconds(250)) return false;
        for (size_t i = 0; i < m_samples.size(); ++i) samples[i] = m_samples[(m_next + i) % m_samples.size()];
        return true;
    }
    std::optional<std::string> TakeMedia() {
        std::lock_guard guard(m_lock);
        return std::exchange(m_media, std::nullopt);
    }
    std::optional<Cover> TakeCover() {
        std::lock_guard guard(m_lock);
        return std::exchange(m_cover, std::nullopt);
    }

private:
    std::mutex m_lock;
    std::array<float, kWindowFrames * 2> m_samples {};
    size_t m_next { 0 };
    std::chrono::steady_clock::time_point m_heard {};
    std::optional<std::string> m_media;
    std::optional<Cover> m_cover;
};

using CoverColors = std::array<std::array<float, 3>, 5>;

// Primary, secondary and tertiary: the commonest colours that differ clearly from each other.
// Then a text colour readable on the primary one, and plain black or white, whichever contrasts more.
inline CoverColors PickColors(const Cover& cover) {
    struct Bucket { double red { 0 }, green { 0 }, blue { 0 }, count { 0 }; };
    std::vector<Bucket> buckets(16 * 16 * 16);
    for (size_t at = 0; at + 4 <= cover.bgra.size(); at += 4) {
        const auto* p = &cover.bgra[at];
        auto& bucket = buckets[(p[2] >> 4) << 8 | (p[1] >> 4) << 4 | p[0] >> 4];
        bucket.red += p[2]; bucket.green += p[1]; bucket.blue += p[0]; bucket.count += 1;
    }
    std::erase_if(buckets, [](const Bucket& bucket) { return bucket.count == 0; });
    std::sort(buckets.begin(), buckets.end(), [](const Bucket& a, const Bucket& b) { return a.count > b.count; });
    using Color = std::array<float, 3>;
    auto light = [](const Color& c) { return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]; };
    std::vector<Color> found;
    for (const auto& bucket : buckets) {
        const double scale = bucket.count * 255.0;
        const Color color { float(bucket.red / scale), float(bucket.green / scale), float(bucket.blue / scale) };
        const bool differs = std::all_of(found.begin(), found.end(), [&](const Color& other) {
            return std::abs(color[0] - other[0]) + std::abs(color[1] - other[1]) + std::abs(color[2] - other[2]) > 0.4f;
        });
        if (differs) found.push_back(color);
        if (found.size() == 3) break;
    }
    if (found.empty()) found.push_back({ 1, 1, 1 });
    const Color contrast = light(found[0]) > 0.5f ? Color { 0, 0, 0 } : Color { 1, 1, 1 };
    while (found.size() < 3) found.push_back(contrast);
    Color text = contrast;
    for (size_t i = 1; i < 3; ++i)
        if (std::abs(light(found[i]) - light(found[0])) > 0.5f) { text = found[i]; break; }
    return { found[0], found[1], found[2], text, contrast };
}
