// SPDX-License-Identifier: GPL-2.0-only
// Separate experimental companion using WPE Baker's GPL scene engine.
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#include <chrono>
#include <thread>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <filesystem>
#include <CLI11.hpp>
#include <new>
#include "JsonNlohmann.hpp"
#include "LiveInput.hpp"
import rstd;
import rstd.cppstd;
import rstd.log;
import wescene.offline_session;
using namespace rstd::prelude;
using namespace rstd::literals;
struct LiveLogger {
    rstd::log::EnvLogger sink { "warn"_str };
    mutable std::atomic<unsigned> lines { 0 };
    mutable std::atomic<unsigned> errors { 0 };
    bool enabled(const rstd::log::Metadata& m) const { return sink.enabled(m); }
    void log(const rstd::log::Record& r) const { if (r.lvl() == rstd::log::Level::Error) errors.fetch_add(1); if (lines.fetch_add(1) < 100) sink.log(r); }
    void flush() const { sink.flush(); }
};
namespace rstd {
template<> struct Impl<log::Log, LiveLogger> : ImplBase<LiveLogger> {
    bool enabled(log::Metadata const& v) const { return this->self().enabled(v); }
    void log(log::Record const& v) const { this->self().log(v); }
    void flush() const { this->self().flush(); }
};
}
namespace {
constexpr size_t kMaxPropertyLine = 48 * 1024;
constexpr size_t kMaxLiveLine = 512 * 1024; // a 256x256 cover in base64 is 342 KiB

// stdin is read with ReadFile, not the CRT: the reader thread is still blocked in it when the
// process exits, and it must not be holding a CRT stream lock at that point.
bool ReadStdinLine(std::string& line, size_t limit) {
    // Pointer lines come many times a second, so whole blocks are read. Only one thread reads at a time.
    static char block[64 * 1024];
    static DWORD count = 0, next = 0;
    line.clear();
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    for (;;) {
        if (next == count) {
            next = 0;
            if (!ReadFile(input, block, sizeof block, &count, nullptr) || count == 0) {
                count = 0;
                return !line.empty();
            }
        }
        const char c = block[next++];
        if (c == '\n') return true;
        if (line.size() >= limit) throw std::runtime_error("a line on stdin is too long");
        line.push_back(c);
    }
}

owe::NJson ParseProperties(const std::string& json) {
    if (json.size() > kMaxPropertyLine) throw std::runtime_error("scene properties exceed 48 KiB");
    auto parsed = owe::ParseNJson(json);
    if (parsed.is_err()) throw std::runtime_error("invalid scene property JSON");
    auto properties = parsed.unwrap();
    if (!properties.is_object() || properties.size() > 512)
        throw std::runtime_error("scene properties must be a bounded object");
    for (const auto& [key, value] : properties.items()) {
        if (key.empty() || key.size() > 256 ||
            !(value.is_boolean() || value.is_number() || value.is_string()) ||
            (value.is_string() && value.get_ref<const std::string&>().size() > 16384))
            throw std::runtime_error("unsupported scene property value");
    }
    return properties;
}

double NowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Asked every frame: the zone or daylight saving can change while a wallpaper runs.
double UtcOffsetMs() {
    TIME_ZONE_INFORMATION zone;
    const DWORD season = GetTimeZoneInformation(&zone);
    if (season == TIME_ZONE_ID_INVALID) return 0.0;
    const LONG extra = season == TIME_ZONE_ID_DAYLIGHT ? zone.DaylightBias :
        season == TIME_ZONE_ID_STANDARD ? zone.StandardBias : 0;
    return -60000.0 * (zone.Bias + extra);
}

// Later lines of stdin are property changes: one object with only the changed keys.
struct LiveUpdates {
    MouseInput mouse;
    MusicInput music;
    std::mutex lock;
    std::deque<std::string> lines;
};

std::shared_ptr<LiveUpdates> ReadUpdates() {
    auto updates = std::make_shared<LiveUpdates>();
    std::thread([updates] {
        try {
            for (std::string line; ReadStdinLine(line, kMaxLiveLine);) {
                if (updates->mouse.Take(line) || updates->music.Take(line)) continue;
                std::lock_guard guard(updates->lock);
                updates->lines.push_back(line);
            }
        } catch (const std::exception&) {
            // An oversized line ends the channel; MayBi restarts the scene when it gets no answer.
        }
    }).detach();
    return updates;
}

// Applies every queued change between two frames and answers each one on stderr, in order:
// "applied N", or "reload N" when only a fresh load of the scene can show it.
void ApplyUpdates(owe::OfflineSession& session, LiveUpdates& updates, unsigned& number) {
    std::deque<std::string> lines;
    {
        std::lock_guard guard(updates.lock);
        lines.swap(updates.lines);
    }
    for (const auto& line : lines) {
        ++number;
        const char* answer = "applied";
        try {
            const auto properties = ParseProperties(line);
            for (const auto& [key, value] : properties.items())
                if (session.userPropertyNeedsReload(key)) answer = "reload";
            if (std::string_view(answer) == "applied")
                for (const auto& [key, value] : properties.items()) session.setUserProperty(key, value);
        } catch (const std::exception&) {
            answer = "reload";
        }
        fprintf(stderr, "MayBi live: %s %u\n", answer, number);
        fflush(stderr);
    }
}

// The song that plays, for scripts and layers that show it. True when something changed.
bool UpdateMedia(owe::OfflineSession& session, MusicInput& music, owe::MediaStatus& status) {
    bool changed = false;
    if (const auto json = music.TakeMedia()) {
        auto parsed = owe::ParseNJson(*json);
        if (parsed.is_ok()) {
            const auto media = parsed.unwrap();
            auto text = [&](const char* key) {
                const auto found = media.is_object() ? media.find(key) : media.end();
                return found != media.end() && found->is_string() ? found->get<std::string>().substr(0, 4096)
                                                                  : std::string();
            };
            const auto state = text("state");
            status.state = state == "playing" ? 1 : state == "paused" ? 2 : 0;
            status.title = text("title");
            status.artist = text("artist");
            status.album = text("album");
            status.album_artist = text("albumArtist");
            changed = true;
        }
    }
    if (const auto cover = music.TakeCover()) {
        status.previous_art_url = status.art_url;
        status.art_url = cover->width == 0 ? "" :
            session.registerMediaCover(cover->width, cover->height, cover->bgra);
        status.art_colors = cover->width == 0 ? owe::MediaStatus {}.art_colors : PickColors(*cover);
        changed = true;
    }
    return changed;
}
}

int main(int argc, char** argv) {
    try {
        LiveLogger logger;
        rstd::log::set_logger(logger);
        rstd::log::set_max_level(rstd::log::LevelFilter::Warn);
        std::string scene, assets;
        bool properties_stdin = false;
        unsigned width = 640, height = 360, fps = 30;
        double epoch_ms = NowMs();
        CLI::App app { "MayBi separate experimental live scene companion" };
        app.add_option("--scene", scene)->required();
        app.add_option("--assets", assets);
        app.add_option("--width", width)->check(CLI::Range(16u, 8192u));
        app.add_option("--height", height)->check(CLI::Range(16u, 8192u));
        app.add_option("--fps", fps)->check(CLI::Range(1u, 120u));
        app.add_flag("--properties-stdin", properties_stdin, "Read one bounded author-property JSON object from stdin before starting");
        auto* fixed_clock = app.add_option("--epoch-ms", epoch_ms, "Fixed clock origin for repeatable isolated diagnostics")->check(CLI::Range(0.0, 32503680000000.0));
        int wideCount = 0;
        auto** wide = CommandLineToArgvW(GetCommandLineW(), &wideCount);
        if (!wide) throw std::runtime_error("command line unavailable");
        std::vector<std::string> args;
        for (int i = 0; i < wideCount; ++i) {
            const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[i], -1, nullptr, 0, nullptr, nullptr);
            if (bytes <= 0) { LocalFree(wide); throw std::runtime_error("invalid command-line Unicode"); }
            std::string value(bytes, '\0');
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[i], -1, value.data(), bytes, nullptr, nullptr);
            value.pop_back(); args.push_back(std::move(value));
        }
        LocalFree(wide);
        std::vector<const char*> pointers;
        for (const auto& arg : args) pointers.push_back(arg.c_str());
        app.parse(static_cast<int>(pointers.size()), pointers.data());
        if (_setmode(_fileno(stdout), _O_BINARY) < 0) throw std::runtime_error("binary stdout unavailable");
        setvbuf(stdout, nullptr, _IONBF, 0);
        owe::SessionConfig config;
        config.source_pkg_path = scene;
        if (assets.empty()) {
            const auto parent = std::filesystem::u8path(scene).parent_path().generic_u8string();
            assets.assign(reinterpret_cast<const char*>(parent.data()), parent.size());
        }
        config.assets_dir = assets;
        config.cache_dir = ""; // no shader/pipeline cache persisted by this host
        config.muted = true;
        if (properties_stdin) {
            // This pipe accepts data only. Do not interpret paths, commands, HTML,
            // or script supplied by a property as host actions.
            std::string json;
            ReadStdinLine(json, kMaxPropertyLine);
            config.user_properties = ParseProperties(json);
        }
        owe::RenderInitInfo info;
        info.width = static_cast<uint16_t>(width);
        info.height = static_cast<uint16_t>(height);
        info.max_readback_bytes = uint64_t(width) * height * 4;
        info.borrow_cpu_readback = true;
        owe::OfflineOptions options;
        options.fps_num = fps; options.fps_den = 1;
        options.epoch_ms = epoch_ms;
        options.live = true;
        const bool computer_clock = fixed_clock->count() == 0;
        if (computer_clock) options.utc_offset_ms = UtcOffsetMs();
        owe::OfflineSession session;
        if (!session.init(std::move(config), std::move(info), options)) throw std::runtime_error(session.error());
        // MayBi asks for live changes through the environment, so an older host simply ignores it
        // and this host keeps its old behaviour when started by an older MayBi.
        std::shared_ptr<LiveUpdates> updates;
        unsigned update_number = 0;
        owe::MediaStatus media;
        auto sound = std::make_unique<owe::audio::PcmWindow>();
        sound->generation = 1;
        sound->sample_rate_hz = owe::audio::kSampleRate;
        sound->channels = owe::audio::kChannels;
        sound->frames = owe::audio::kWindowFrames;
        int sound_wanted = -1;
        if (properties_stdin && GetEnvironmentVariableW(L"MAYBI_SCENE_LIVE", nullptr, 0) > 0) {
            updates = ReadUpdates();
            fprintf(stderr, "MayBi live: properties 1\n");
            // An older MayBi does not know this line and never sends the pointer.
            fprintf(stderr, "MayBi live: mouse 1\nMayBi live: media 1\n");
            fflush(stderr);
        }
        std::vector<uint8_t> bgra(uint64_t(width) * height * 4);
        const double dt = 1.0 / fps;
        auto deadline = std::chrono::steady_clock::now();
        const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(dt));
        bool errors_reported = false;
        for (uint64_t n = 0;; ++n) {
            owe::OfflineFrameInput input;
            if (updates) {
                ApplyUpdates(session, *updates, update_number);
                const auto mouse = updates->mouse.NextFrame();
                input.cursor_x = mouse.x;
                input.cursor_y = mouse.y;
                input.cursor_in_window = mouse.inside;
                input.mouse_buttons_down = mouse.buttons;
                if (UpdateMedia(session, updates->music, media)) input.media = Some(owe::MediaStatus(media));
                // Tells MayBi when to capture sound: most scenes never look at it.
                if (const int wanted = session.wantsAudio() ? 1 : 0; wanted != sound_wanted) {
                    sound_wanted = wanted;
                    fprintf(stderr, "MayBi live: audio %d\n", wanted);
                    fflush(stderr);
                }
                if (sound_wanted == 1 && updates->music.Window(sound->samples.data())) {
                    ++sound->sequence;
                    input.pcm = Some(owe::audio::PcmWindow(*sound));
                }
            }
            if (computer_clock) session.syncClock(NowMs(), UtcOffsetMs());
            if (!session.step(n, dt, input)) throw std::runtime_error(session.error());
            if (!errors_reported && (logger.errors.load() || !session.sourceScriptErrors().empty())) {
                // One bad layer or script must not take the whole wallpaper down. Give up only when
                // nothing at all is drawn: MayBi then shows the cover instead of an empty screen.
                if (n == 0 && session.readback().compiled_scene_passes == 0)
                    throw std::runtime_error("no layer of the scene could be drawn");
                errors_reported = true;
                fprintf(stderr, "MayBi live: part of the scene has errors, the rest keeps playing\n");
                fflush(stderr);
            }
            {
                const auto& frame = session.readback();
                const auto rgba = frame.pixelBytes();
                if (frame.width != width || frame.height != height || frame.row_pitch < width * 4 || rgba.size() < uint64_t(frame.row_pitch) * height)
                    throw std::runtime_error("unexpected scene frame layout");
                for (size_t y = 0; y < height; ++y)
                    for (size_t x = 0; x < width; ++x) {
                        const size_t src = y * frame.row_pitch + x * 4, dst = (y * width + x) * 4;
                        bgra[dst] = rgba[src+2]; bgra[dst+1] = rgba[src+1]; bgra[dst+2] = rgba[src]; bgra[dst+3] = rgba[src+3];
                    }
            }
            // Release the mapped frame before the output pipe can block.
            if (!session.releaseBorrowedPixels()) throw std::runtime_error("could not release borrowed scene frame");
            if (fwrite(bgra.data(), 1, bgra.size(), stdout) != bgra.size()) return 0;
            deadline += period;
            const auto now = std::chrono::steady_clock::now();
            if (deadline < now) deadline = now; // bounded catch-up, no burst backlog
            std::this_thread::sleep_until(deadline);
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "MayBi live: %.2048s\n", e.what());
        return 1;
    }
}
