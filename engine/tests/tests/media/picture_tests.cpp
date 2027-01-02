// WebP 与 GIF 图片（owe::media::ReadPictureInfo / DecodePicture）。
// 夹具在 tests/media/fixtures，由 Pillow 生成；*.rgba 是 Pillow（libwebp 与它自己的 GIF 解码）逐帧合成的画面：
//   parts.webp：无损动图，帧只画变化的一块，带半透明、叠加与清除；第二帧延迟为 0
//   parts.gif：带透明色、每帧放完清除；第二帧延迟 10 ms
//   photo.webp：有损静态图 32x16，左半红，右半蓝且半透明

#include <gtest/gtest.h>

#include <cstdio>

import rstd.cppstd;
import owe.media;

namespace
{

using Bytes = std::vector<std::uint8_t>;

auto Read(const char* name) -> Bytes {
    Bytes bytes;
    if (auto* file = std::fopen((std::string(OWE_MEDIA_FIXTURE_DIR) + "/" + name).c_str(), "rb")) {
        std::uint8_t part[4096];
        while (const auto count = std::fread(part, 1, sizeof(part), file)) bytes.insert(bytes.end(), part, part + count);
        std::fclose(file);
    }
    return bytes;
}

// 与参考画面逐像素比；全透明像素的颜色不算。
void ExpectFrames(const char* name, const std::vector<double>& delays) {
    const auto bytes    = Read(name);
    const auto expected = Read((std::string(name) + ".rgba").c_str());
    const auto info     = owe::media::ReadPictureInfo(bytes);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->width, 24u);
    EXPECT_EQ(info->height, 16u);
    ASSERT_EQ(info->delays.size(), delays.size());
    for (std::size_t i = 0; i < delays.size(); ++i) EXPECT_NEAR(info->delays[i], delays[i], 1e-6) << i;

    const auto picture = owe::media::DecodePicture(bytes, *info, 24, 16, 100);
    ASSERT_TRUE(picture);
    ASSERT_EQ(picture->frames.size(), delays.size());
    constexpr std::size_t kSize = 24 * 16 * 4;
    ASSERT_EQ(expected.size(), kSize * delays.size());
    int wrong = 0;
    for (std::size_t frame = 0; frame < delays.size(); ++frame) {
        for (std::size_t at = 0; at < kSize; at += 4) {
            const auto* got  = picture->frames[frame].get() + at;
            const auto* want = expected.data() + frame * kSize + at;
            if (got[3] == 0 && want[3] == 0) continue;
            for (int i = 0; i < 4; ++i) wrong += std::abs(got[i] - want[i]) > 2;
        }
    }
    EXPECT_EQ(wrong, 0);
}

TEST(Picture, MovingWebpIsComposed) { ExpectFrames("parts.webp", { 0.04, 0.1, 0.06, 0.07, 0.08, 0.09 }); }

TEST(Picture, MovingGifIsComposed) { ExpectFrames("parts.gif", { 0.04, 0.1, 0.06, 0.07, 0.08, 0.09 }); }

TEST(Picture, StillWebpKeepsItsAlpha) {
    const auto bytes = Read("photo.webp");
    const auto info  = owe::media::ReadPictureInfo(bytes);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->delays.size(), 1u);
    const auto picture = owe::media::DecodePicture(bytes, *info, 16, 8, 1);
    ASSERT_TRUE(picture);
    const auto* left  = picture->frames[0].get() + (4 * 16 + 3) * 4;
    const auto* right = left + 9 * 4;
    EXPECT_GT(left[0], 240);
    EXPECT_LT(left[2], 15);
    EXPECT_EQ(left[3], 255);
    EXPECT_LT(right[0], 15);
    EXPECT_GT(right[2], 240);
    EXPECT_NEAR(right[3], 128, 2);
}

TEST(Picture, LongMovingPictureIsMadeSmaller) {
    const auto bytes = Read("parts.gif");
    const auto info  = owe::media::ReadPictureInfo(bytes);
    ASSERT_TRUE(info);
    const auto picture = owe::media::DecodePicture(bytes, *info, 6000, 4000, 100);
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->frames.size(), 6u);
    EXPECT_LE(std::uint64_t(picture->width) * picture->height * 6, owe::media::kPicturePixels);
    EXPECT_NEAR(double(picture->width) / picture->height, 1.5, 0.01);
}

// 截断与逐字节改坏都不能崩；解得出来时帧数与容器说的一致。
TEST(Picture, DamagedFilesAreSafe) {
    for (const char* name : { "parts.webp", "parts.gif", "photo.webp" }) {
        const auto whole = Read(name);
        ASSERT_FALSE(whole.empty());
        const auto expect_safe = [&](const Bytes& bytes) {
            const auto info = owe::media::ReadPictureInfo(bytes);
            if (! info) return;
            if (const auto picture = owe::media::DecodePicture(bytes, *info, 24, 16, 100))
                EXPECT_EQ(picture->frames.size(), std::min<std::size_t>(info->delays.size(), 100));
        };
        for (std::size_t size = 0; size < whole.size(); ++size) expect_safe(Bytes(whole.begin(), whole.begin() + size));
        for (std::size_t at = 0; at < whole.size(); ++at) {
            auto bytes = whole;
            bytes[at] ^= 0x5a;
            expect_safe(bytes);
        }
    }
}

TEST(Picture, OtherFilesAreLeftAlone) {
    EXPECT_FALSE(owe::media::ReadPictureInfo({}));
    EXPECT_FALSE(owe::media::ReadPictureInfo(Read("tail-cut.mp4")));
}

} // namespace
