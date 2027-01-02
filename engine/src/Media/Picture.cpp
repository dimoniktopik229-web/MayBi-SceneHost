module;
// make_unique 之前先包含 <new>，避开 clang 22 的 operator new 歧义。
#include <new>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

module owe.media;

import rstd.cppstd;

// WebP 与 GIF。GIF 由 libavformat 分帧、libavcodec 合成整幅画面；动态 WebP 本版 FFmpeg 不认，
// 在这里按容器规范拆帧，逐帧当静态 WebP 解码，再自己叠到画布上。
namespace owe::media
{

namespace
{

using Bytes = std::span<const std::uint8_t>;

constexpr std::uint32_t kMaxSide   = 16384;
constexpr std::uint64_t kMaxPixels = 128ull * 1024 * 1024;
constexpr std::size_t   kMaxFrames = 2000;
constexpr double        kDefaultDelay = 0.1;

// 与浏览器一致：延迟短于 20 ms（多为 0）的帧按 100 ms 放。
auto frame_delay(double seconds) -> double { return seconds < 0.0199 ? kDefaultDelay : seconds; }

auto u16(const std::uint8_t* at) -> std::uint32_t { return std::uint32_t(at[0]) | std::uint32_t(at[1]) << 8; }
auto u24(const std::uint8_t* at) -> std::uint32_t { return u16(at) | std::uint32_t(at[2]) << 16; }
auto u32le(const std::uint8_t* at) -> std::uint32_t { return u24(at) | std::uint32_t(at[3]) << 24; }
auto tag(const std::uint8_t* at, const char* name) -> bool { return std::memcmp(at, name, 4) == 0; }

auto is_webp(Bytes bytes) -> bool {
    return bytes.size() >= 12 && tag(bytes.data(), "RIFF") && tag(bytes.data() + 8, "WEBP");
}
auto is_gif(Bytes bytes) -> bool {
    return bytes.size() >= 10 &&
           (std::memcmp(bytes.data(), "GIF87a", 6) == 0 || std::memcmp(bytes.data(), "GIF89a", 6) == 0);
}
auto sane(std::uint32_t width, std::uint32_t height) -> bool {
    return width > 0 && height > 0 && width <= kMaxSide && height <= kMaxSide &&
           std::uint64_t(width) * height <= kMaxPixels;
}

// 依次取出 RIFF 块；长度越过结尾的块截到结尾。返回 false 表示没有了。
struct Chunks {
    Bytes               rest;
    const std::uint8_t* name { nullptr };
    Bytes               body {};

    auto next() -> bool {
        if (rest.size() < 8) return false;
        name              = rest.data();
        const auto length = std::min<std::size_t>(u32le(rest.data() + 4), rest.size() - 8);
        body              = rest.subspan(8, length);
        rest              = rest.subspan(std::min(rest.size(), 8 + length + (length & 1)));
        return true;
    }
};

struct WebpFrame {
    std::uint32_t x {}, y {}, width {}, height {};
    double        delay { kDefaultDelay };
    bool          clear_after {};
    bool          blend {};
    Bytes         chunks;
};

// 动态 WebP 的全部帧；静态图返回空。
auto webp_frames(Bytes bytes) -> std::vector<WebpFrame> {
    std::vector<WebpFrame> frames;
    Chunks                 chunks { .rest = bytes.subspan(12) };
    while (frames.size() < kMaxFrames && chunks.next()) {
        if (! tag(chunks.name, "ANMF") || chunks.body.size() < 16) continue;
        const auto* at = chunks.body.data();
        frames.push_back({ .x           = u24(at) * 2,
                           .y           = u24(at + 3) * 2,
                           .width       = u24(at + 6) + 1,
                           .height      = u24(at + 9) + 1,
                           .delay       = frame_delay(u24(at + 12) / 1000.0),
                           .clear_after = (at[15] & 1) != 0,
                           .blend       = (at[15] & 2) == 0,
                           .chunks      = chunks.body.subspan(16) });
    }
    return frames;
}

// 把一帧的图像块包成独立的静态 WebP。
auto still_webp(const WebpFrame& frame) -> std::vector<std::uint8_t> {
    std::vector<std::uint8_t> file;
    const auto put = [&](const void* data, std::size_t size) {
        const auto* first = static_cast<const std::uint8_t*>(data);
        file.insert(file.end(), first, first + size);
    };
    const auto number = [&](std::uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) file.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
    };
    put("RIFF", 4);
    number(static_cast<std::uint32_t>(4 + 18 + frame.chunks.size()), 4);
    put("WEBPVP8X", 8);
    number(10, 4);
    number(0x10, 4); // 可能带透明度
    number(frame.width - 1, 3);
    number(frame.height - 1, 3);
    put(frame.chunks.data(), frame.chunks.size());
    return file;
}

// 缩放成紧密排列的 RGBA8。
struct Scaler {
    SwsContext* context { nullptr };

    Scaler()                         = default;
    Scaler(const Scaler&)            = delete;
    Scaler& operator=(const Scaler&) = delete;
    ~Scaler() { sws_freeContext(context); }

    auto run(const std::uint8_t* const planes[], const int strides[], int from_width, int from_height,
             AVPixelFormat format, std::uint8_t* target, std::uint32_t width, std::uint32_t height) -> bool {
        context = sws_getCachedContext(context, from_width, from_height, format, static_cast<int>(width),
                                       static_cast<int>(height), AV_PIX_FMT_RGBA,
                                       SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT, nullptr,
                                       nullptr, nullptr);
        if (! context) return false;
        std::uint8_t* const targets[] { target, nullptr, nullptr, nullptr };
        const int           steps[] { static_cast<int>(width * 4), 0, 0, 0 };
        return sws_scale(context, planes, strides, 0, from_height, targets, steps) > 0;
    }
};

struct Codec {
    AVCodecContext* context { nullptr };
    AVFrame*        frame { nullptr };
    AVPacket*       packet { nullptr };
    Scaler          scaler;

    Codec()                        = default;
    Codec(const Codec&)            = delete;
    Codec& operator=(const Codec&) = delete;
    ~Codec() {
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&context);
    }

    auto open(AVCodecID id, const AVCodecParameters* parameters) -> bool {
        const AVCodec* codec = avcodec_find_decoder(id);
        if (! codec) return false;
        context = avcodec_alloc_context3(codec);
        frame   = av_frame_alloc();
        packet  = av_packet_alloc();
        if (! context || ! frame || ! packet) return false;
        if (parameters && avcodec_parameters_to_context(context, parameters) < 0) return false;
        context->thread_count = 1;
        context->max_pixels   = static_cast<std::int64_t>(kMaxPixels);
        return avcodec_open2(context, codec, nullptr) == 0;
    }
    // packet 里已放好一幅图的数据。
    auto decode() -> bool {
        return avcodec_send_packet(context, packet) == 0 && avcodec_receive_frame(context, frame) == 0;
    }
    auto decode(Bytes bytes) -> bool {
        av_packet_unref(packet);
        if (bytes.size() > (std::size_t(1) << 30) || av_new_packet(packet, static_cast<int>(bytes.size())) < 0)
            return false;
        std::memcpy(packet->data, bytes.data(), bytes.size());
        return decode();
    }
    auto write(std::uint8_t* target, std::uint32_t width, std::uint32_t height) -> bool {
        return scaler.run(frame->data, frame->linesize, frame->width, frame->height,
                          static_cast<AVPixelFormat>(frame->format), target, width, height);
    }
};

// 从内存里读 GIF。
struct GifReader {
    struct Cursor {
        Bytes         bytes;
        std::uint64_t at { 0 };
    } cursor;
    AVFormatContext* format { nullptr };
    AVIOContext*     io { nullptr };

    explicit GifReader(Bytes bytes): cursor { .bytes = bytes } {}
    GifReader(const GifReader&)            = delete;
    GifReader& operator=(const GifReader&) = delete;
    ~GifReader() {
        if (format) avformat_close_input(&format);
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    }

    static int read(void* opaque, std::uint8_t* target, int size) {
        auto&      cursor = *static_cast<Cursor*>(opaque);
        const auto count  = std::min<std::uint64_t>(cursor.bytes.size() - cursor.at, static_cast<std::uint64_t>(size));
        if (count == 0) return AVERROR_EOF;
        std::memcpy(target, cursor.bytes.data() + cursor.at, count);
        cursor.at += count;
        return static_cast<int>(count);
    }
    static std::int64_t seek(void* opaque, std::int64_t offset, int whence) {
        auto&      cursor = *static_cast<Cursor*>(opaque);
        const auto size   = static_cast<std::int64_t>(cursor.bytes.size());
        whence &= ~AVSEEK_FORCE;
        if (whence == AVSEEK_SIZE) return size;
        if (whence == SEEK_CUR) offset += static_cast<std::int64_t>(cursor.at);
        if (whence == SEEK_END) offset += size;
        if (offset < 0 || offset > size) return AVERROR(EINVAL);
        cursor.at = static_cast<std::uint64_t>(offset);
        return offset;
    }

    auto open() -> bool {
        constexpr int kBuffer = 32 * 1024;
        auto*         buffer  = static_cast<std::uint8_t*>(av_malloc(kBuffer));
        if (! buffer) return false;
        io = avio_alloc_context(buffer, kBuffer, 0, &cursor, &read, nullptr, &seek);
        if (! io) {
            av_free(buffer);
            return false;
        }
        const auto* gif = av_find_input_format("gif");
        format          = avformat_alloc_context();
        if (! gif || ! format) return false;
        format->pb = io;
        format->flags |= AVFMT_FLAG_CUSTOM_IO;
        // 失败时 avformat_open_input 自己释放 format 并置空。
        return avformat_open_input(&format, nullptr, gif, nullptr) == 0 && format->nb_streams == 1;
    }
    auto next(AVPacket* packet) -> bool {
        av_packet_unref(packet);
        return av_read_frame(format, packet) == 0;
    }
};

// 把一帧叠到画布上（两边都是未预乘的 RGBA8）；越出画布的部分不画。
void draw(std::uint8_t* canvas, std::uint32_t canvas_width, std::uint32_t canvas_height,
          const std::uint8_t* picture, const WebpFrame& frame) {
    for (std::uint32_t y = 0; y < frame.height && frame.y + y < canvas_height; ++y) {
        auto*       to   = canvas + (std::size_t(frame.y + y) * canvas_width + frame.x) * 4;
        const auto* from = picture + std::size_t(y) * frame.width * 4;
        for (std::uint32_t x = 0; x < frame.width && frame.x + x < canvas_width; ++x, to += 4, from += 4) {
            if (! frame.blend || from[3] == 255) {
                std::memcpy(to, from, 4);
            } else if (from[3] != 0) {
                const std::uint32_t over  = from[3];
                const std::uint32_t under = to[3] * (255u - over) / 255u;
                const std::uint32_t alpha = over + under;
                for (int i = 0; i < 3; ++i)
                    to[i] = static_cast<std::uint8_t>((from[i] * over + to[i] * under + alpha / 2) / alpha);
                to[3] = static_cast<std::uint8_t>(alpha);
            }
        }
    }
}

void clear(std::uint8_t* canvas, std::uint32_t canvas_width, std::uint32_t canvas_height,
           const WebpFrame& frame) {
    const auto width = std::min(frame.width, canvas_width - frame.x);
    for (std::uint32_t y = frame.y; y < canvas_height && y - frame.y < frame.height; ++y)
        std::memset(canvas + (std::size_t(y) * canvas_width + frame.x) * 4, 0, std::size_t(width) * 4);
}

} // namespace

auto ReadPictureInfo(std::span<const std::uint8_t> bytes) -> std::optional<PictureInfo> {
    PictureInfo info;
    if (is_gif(bytes)) {
        info.width  = u16(bytes.data() + 6);
        info.height = u16(bytes.data() + 8);
        GifReader reader(bytes);
        AVPacket* packet = av_packet_alloc();
        if (packet && reader.open()) {
            const auto unit = av_q2d(reader.format->streams[0]->time_base);
            while (info.delays.size() < kMaxFrames && reader.next(packet))
                info.delays.push_back(frame_delay(static_cast<double>(packet->duration) * unit));
        }
        av_packet_free(&packet);
    } else if (is_webp(bytes)) {
        Chunks chunks { .rest = bytes.subspan(12) };
        while (info.width == 0 && chunks.next()) {
            const auto* at = chunks.body.data();
            if (tag(chunks.name, "VP8X") && chunks.body.size() >= 10) {
                info.width  = u24(at + 4) + 1;
                info.height = u24(at + 7) + 1;
            } else if (tag(chunks.name, "VP8L") && chunks.body.size() >= 5) {
                const auto packed = u32le(at + 1);
                info.width        = (packed & 0x3fff) + 1;
                info.height       = (packed >> 14 & 0x3fff) + 1;
            } else if (tag(chunks.name, "VP8 ") && chunks.body.size() >= 10) {
                info.width  = u16(at + 6) & 0x3fff;
                info.height = u16(at + 8) & 0x3fff;
            }
        }
        for (const auto& frame : webp_frames(bytes)) info.delays.push_back(frame.delay);
        if (info.delays.empty()) info.delays.push_back(kDefaultDelay);
    }
    if (info.delays.empty() || ! sane(info.width, info.height)) return std::nullopt;
    return info;
}

auto DecodePicture(std::span<const std::uint8_t> bytes, const PictureInfo& info, std::uint32_t width,
                   std::uint32_t height, std::size_t max_frames) -> std::optional<Picture> {
    const auto count = std::min(info.delays.size(), max_frames);
    if (count == 0 || ! sane(width, height) || ! sane(info.width, info.height)) return std::nullopt;
    const auto total = static_cast<double>(width) * height * static_cast<double>(count);
    if (count > 1 && total > static_cast<double>(kPicturePixels)) {
        const auto ratio = std::sqrt(static_cast<double>(kPicturePixels) / total);
        width            = std::max(1u, static_cast<std::uint32_t>(width * ratio));
        height           = std::max(1u, static_cast<std::uint32_t>(height * ratio));
    }
    Picture    picture { .width = width, .height = height, .frames = {} };
    const auto size   = std::size_t(width) * height * 4;
    const auto pixels = [&] { return std::make_unique<std::uint8_t[]>(size); };
    // 收下一帧；没解出来就沿用上一帧。第一帧必须解出来。
    const auto keep = [&](bool good, std::unique_ptr<std::uint8_t[]> next) {
        if (! good) {
            if (picture.frames.empty()) return false;
            std::memcpy(next.get(), picture.frames.back().get(), size);
        }
        picture.frames.push_back(std::move(next));
        return true;
    };

    Codec codec;
    if (is_gif(bytes)) {
        GifReader reader(bytes);
        if (! reader.open() || ! codec.open(AV_CODEC_ID_GIF, reader.format->streams[0]->codecpar))
            return std::nullopt;
        while (picture.frames.size() < count) {
            auto       next = pixels();
            const bool good = reader.next(codec.packet) && codec.decode() && codec.write(next.get(), width, height);
            if (! keep(good, std::move(next))) return std::nullopt;
        }
        return picture;
    }
    if (! is_webp(bytes) || ! codec.open(AV_CODEC_ID_WEBP, nullptr)) return std::nullopt;
    const auto frames = webp_frames(bytes);
    if (frames.empty()) {
        auto       next = pixels();
        const bool good = codec.decode(bytes) && codec.write(next.get(), width, height);
        if (! keep(good, std::move(next))) return std::nullopt;
        return picture;
    }
    std::vector<std::uint8_t> canvas(std::size_t(info.width) * info.height * 4);
    std::vector<std::uint8_t> part;
    Scaler                    shrink; // 画布 → 目标尺寸
    for (const auto& frame : frames) {
        if (picture.frames.size() == count) break;
        auto next = pixels();
        bool good = false;
        if (sane(frame.width, frame.height) && frame.x < info.width && frame.y < info.height &&
            codec.decode(still_webp(frame))) {
            part.resize(std::size_t(frame.width) * frame.height * 4);
            if (codec.write(part.data(), frame.width, frame.height)) {
                draw(canvas.data(), info.width, info.height, part.data(), frame);
                const std::uint8_t* const planes[] { canvas.data(), nullptr, nullptr, nullptr };
                const int                 strides[] { static_cast<int>(info.width * 4), 0, 0, 0 };
                good = shrink.run(planes, strides, static_cast<int>(info.width), static_cast<int>(info.height),
                                  AV_PIX_FMT_RGBA, next.get(), width, height);
                if (frame.clear_after) clear(canvas.data(), info.width, info.height, frame);
            }
        }
        if (! keep(good, std::move(next))) return std::nullopt;
    }
    return picture;
}

} // namespace owe::media
