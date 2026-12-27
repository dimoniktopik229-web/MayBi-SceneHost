#include <gtest/gtest.h>

#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

import eigen;
import rstd.cppstd;
import wescene.core;
import wescene.fs;
import wescene.pkg_fs;
import wescene.pkg.parse;
import wescene.scene;
import wescene.spec_names;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::sync::Arc;

namespace
{

// 夹具构造时记下的字段位置（名字 → 文件偏移），表驱动用例据此改写字段、算期望的核对点偏移。
using Marks = std::map<std::string, std::size_t, std::less<>>;

void Mark(Marks* at, const char* name, std::size_t offset) {
    if (at) (*at)[name] = offset;
}

void AppendU32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

void AppendU16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8));
}

void AppendFloat(std::vector<std::uint8_t>& bytes, float value) {
    AppendU32(bytes, std::bit_cast<std::uint32_t>(value));
}

void AppendString(std::vector<std::uint8_t>& bytes, std::string_view text) {
    bytes.insert(bytes.end(), text.begin(), text.end());
    bytes.push_back(0);
}

std::vector<std::uint8_t> MdlPrefix(std::uint32_t meshes = 0) {
    std::vector<std::uint8_t> bytes;
    AppendString(bytes, "MDLV0023");
    AppendU32(bytes, 0);
    AppendU32(bytes, 1);
    AppendU32(bytes, meshes);
    return bytes;
}

std::size_t BeginMdlBlock(std::vector<std::uint8_t>& bytes, std::string_view tag) {
    AppendString(bytes, tag);
    auto offset = bytes.size();
    AppendU32(bytes, 0);
    return offset;
}

void FinishMdlBlock(std::vector<std::uint8_t>& bytes, std::size_t end_field) {
    auto end = static_cast<std::uint32_t>(bytes.size());
    for (unsigned i = 0; i < 4; ++i)
        bytes[end_field + i] = static_cast<std::uint8_t>(end >> (i * 8));
}

void AppendEmptyMdls(std::vector<std::uint8_t>& bytes, std::uint16_t extras = 0) {
    auto end_field = BeginMdlBlock(bytes, "MDLS0004");
    AppendU16(bytes, 0); // bones
    AppendU16(bytes, 0); // padding
    AppendU16(bytes, extras);
    bytes.insert(bytes.end(), 12, 0); // header fields and three absent metadata arrays
    FinishMdlBlock(bytes, end_field);
}

void AppendAffine(std::vector<std::uint8_t>& bytes, float x, float y) {
    for (float value : { 1.0f,
                         0.0f,
                         0.0f,
                         0.0f,
                         0.0f,
                         1.0f,
                         0.0f,
                         0.0f,
                         0.0f,
                         0.0f,
                         1.0f,
                         0.0f,
                         x,
                         y,
                         0.0f,
                         1.0f })
        AppendFloat(bytes, value);
}

void AppendBone(std::vector<std::uint8_t>& bytes, std::uint32_t parent, float x, float y) {
    AppendString(bytes, "");
    AppendU32(bytes, 3); // IK chain bone
    AppendU32(bytes, parent);
    AppendU32(bytes, 64);
    AppendAffine(bytes, x, y);
    AppendString(bytes, "{}");
}

void AppendBoneFrames(std::vector<std::uint8_t>& bytes, float x, float y) {
    for (unsigned frame = 0; frame < 2; ++frame) {
        AppendFloat(bytes, x);
        AppendFloat(bytes, y);
        AppendFloat(bytes, 0.0f);
        for (unsigned i = 0; i < 3; ++i) AppendFloat(bytes, 0.0f);
        for (unsigned i = 0; i < 3; ++i) AppendFloat(bytes, 1.0f);
    }
}

std::vector<std::uint8_t> MdlWithIkRig(float end_segment_length = 3.0f, Marks* at = nullptr) {
    auto bytes    = MdlPrefix();
    auto mdls_end = BeginMdlBlock(bytes, "MDLS0004");
    Mark(at, "mdls_end", mdls_end);
    AppendU16(bytes, 3);
    AppendU16(bytes, 0);
    AppendBone(bytes, owe::Puppet::NO_PARENT, 0.0f, 0.0f);
    AppendBone(bytes, 0, 2.0f, 0.0f);
    AppendBone(bytes, 1, 3.0f, 0.0f);

    AppendU16(bytes, 2); // one paired-controller set
    bytes.push_back(0);
    AppendU32(bytes, 2);
    AppendU32(bytes, 1);
    AppendAffine(bytes, 0.0f, 4.0f);
    bytes.push_back(0);
    AppendU32(bytes, 2);
    AppendU32(bytes, 0);
    AppendAffine(bytes, 5.0f, 0.0f);

    bytes.push_back(0);
    AppendU32(bytes, 0);
    AppendU16(bytes, 3);
    Mark(at, "ik_lengths", bytes.size());
    AppendFloat(bytes, 0.0f);
    AppendFloat(bytes, 2.0f);
    AppendFloat(bytes, end_segment_length);
    Mark(at, "ik_child_count", bytes.size());
    AppendU16(bytes, 1);
    AppendU32(bytes, 1);
    AppendFloat(bytes, 1.0f);
    AppendFloat(bytes, 0.0f);
    AppendFloat(bytes, 0.0f);
    AppendU16(bytes, 1);
    AppendU32(bytes, 2);
    AppendFloat(bytes, 1.0f);
    AppendFloat(bytes, 0.0f);
    AppendFloat(bytes, 0.0f);
    AppendU16(bytes, 0);

    AppendU16(bytes, 1);
    AppendU32(bytes, 0);
    AppendU32(bytes, 1);
    AppendU32(bytes, 1);
    AppendU16(bytes, 1);
    AppendU32(bytes, 0);
    AppendU16(bytes, 1);
    AppendU32(bytes, 2);
    AppendU32(bytes, 1);
    AppendFloat(bytes, 5.0f);
    AppendU32(bytes, 0);
    AppendU16(bytes, 3);
    Mark(at, "ik_chain_path", bytes.size());
    AppendU32(bytes, 0);
    AppendU32(bytes, 1);
    AppendU32(bytes, 2);
    bytes.insert(bytes.end(), 3, 0); // absent metadata trailer tables
    FinishMdlBlock(bytes, mdls_end);

    auto mdla_end = BeginMdlBlock(bytes, "MDLA0003");
    AppendU32(bytes, 1);
    AppendU32(bytes, 1);
    AppendU32(bytes, 0);
    AppendString(bytes, "clip");
    AppendString(bytes, "loop");
    AppendFloat(bytes, 1.0f);
    Mark(at, "anim_length", bytes.size());
    AppendU32(bytes, 1); // length: two samples
    AppendU32(bytes, 0);
    AppendU32(bytes, 3);
    for (float x : { 0.0f, 2.0f, 3.0f }) {
        AppendU32(bytes, 0);
        AppendU32(bytes, 72);
        AppendBoneFrames(bytes, x, 0.0f);
    }
    AppendU32(bytes, 0); // trans_flag
    Mark(at, "controller_track_size", bytes.size());
    AppendU32(bytes, 72);
    AppendBoneFrames(bytes, 0.0f, 4.0f);
    AppendU32(bytes, 0); // next track separator
    AppendU32(bytes, 72);
    AppendBoneFrames(bytes, 5.0f, 0.0f);
    AppendU32(bytes, 0); // controller-track trailer
    bytes.push_back(0);  // no per-bone blend curves
    AppendU32(bytes, 0); // no animation events
    FinishMdlBlock(bytes, mdla_end);
    return bytes;
}

std::vector<std::uint8_t> MdlWithPlayMode(std::string_view mode, bool terminated) {
    auto bytes = MdlPrefix();
    AppendEmptyMdls(bytes);
    auto end_field = BeginMdlBlock(bytes, "MDLA0001");
    AppendU32(bytes, 1); // animations
    AppendU32(bytes, 1); // id
    AppendU32(bytes, 0);
    AppendString(bytes, "clip");
    bytes.insert(bytes.end(), mode.begin(), mode.end());
    if (terminated) {
        bytes.push_back(0);
        bytes.insert(bytes.end(), 20, 0); // fps、length、flags、骨骼轨数、事件数
    }
    FinishMdlBlock(bytes, end_field);
    if (! terminated) bytes.push_back(0); // must not be consumed beyond MDLA's boundary
    return bytes;
}

// MDLA0006，两条无骨骼动画：第一条的 flags 由参数给（0x400 位带源动画引用尾块），第二条普通。
std::vector<std::uint8_t> MdlaV6WithFirstFlags(std::uint32_t flags) {
    auto bytes = MdlPrefix();
    AppendEmptyMdls(bytes);
    auto end_field = BeginMdlBlock(bytes, "MDLA0006");
    AppendU32(bytes, 2); // animations
    struct Clip {
        std::uint32_t    id;
        std::string_view name;
        std::string_view mode;
        std::uint32_t    flags;
    };
    for (const Clip& clip : { Clip { 46, "Glance", "", flags }, Clip { 47, "clip", "loop", 0 } }) {
        AppendU32(bytes, clip.id);
        AppendU32(bytes, 0);
        AppendString(bytes, clip.name);
        AppendString(bytes, clip.mode);
        AppendFloat(bytes, 30.0f);
        AppendU32(bytes, 1); // length
        AppendU32(bytes, clip.flags);
        AppendU32(bytes, 0); // bone tracks
        AppendU32(bytes, 0); // trans_flag
        bytes.push_back(0);  // no per-bone blend curves
        bytes.push_back(0);  // no v4 events
        for (float v : { -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f }) AppendFloat(bytes, v); // AABB
        bytes.push_back(0); // no scalar curves
        if (clip.flags & 0x400) {
            AppendU32(bytes, 1); // 源动画序号
            AppendU16(bytes, 0);
            AppendU32(bytes, 1); // 帧数
            AppendU32(bytes, 0);
            AppendU32(bytes, 0xFFFFFFFFu);
        }
        AppendU32(bytes, 1); // events
        AppendU32(bytes, 0);
        AppendString(bytes, R"({"frame":0,"name":"e"})");
    }
    FinishMdlBlock(bytes, end_field);
    return bytes;
}

bool ParseMdlBytes(const std::vector<std::uint8_t>& bytes, owe::Services& context,
                   owe::Mdl* parsed_mdl = nullptr) {
    static unsigned serial = 0;
    auto root = std::filesystem::temp_directory_path() /
                ("owe-mdl-parser-errors-" + std::to_string(rstd::process::id().to_primitive()) +
                 "-" + std::to_string(++serial));
    if (! std::filesystem::create_directory(root)) {
        ADD_FAILURE() << "Could not create a new MDL fixture directory";
        return false;
    }
    auto file = root / "fixture.mdl";
    {
        std::ofstream output(file, std::ios::binary);
        output.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        EXPECT_TRUE(output.good());
    }
    bool parsed = false;
    {
        auto physical = owe::fs::make_physical_fs(owe::fs::ToPath(root.string()));
        if (physical.is_err()) {
            ADD_FAILURE() << "Could not mount the MDL fixture directory";
        } else {
            owe::fs::VFS vfs;
            auto mounted = vfs.mount("/assets"_str, rstd::move(physical).unwrap_unchecked());
            EXPECT_TRUE(mounted.is_ok());
            if (mounted.is_ok()) {
                owe::Mdl local_mdl;
                auto&    mdl = parsed_mdl == nullptr ? local_mdl : *parsed_mdl;
                parsed       = owe::MdlParser::Parse("fixture.mdl"_str, vfs, mdl, &context);
            }
        }
    }
    std::filesystem::remove(file);
    std::filesystem::remove(root);
    return parsed;
}

bool HasDiagnostic(const owe::Services& context, std::string_view text) {
    return std::any_of(
        context.diagnostics.begin(), context.diagnostics.end(), [&](const auto& message) {
            return message.find(text) != std::string::npos;
        });
}

std::uint32_t MaxMeshIndex(const owe::Mdl::Mesh& mesh) {
    std::uint32_t max_index = 0;
    for (const auto& tri : mesh.indices) {
        for (std::uint32_t idx : tri) max_index = std::max(max_index, idx);
    }
    return max_index;
}

std::uint32_t CountUvSeamTriangles(const owe::Mdl::Mesh& mesh) {
    std::uint32_t seam_triangles = 0;
    for (const auto& tri : mesh.indices) {
        float min_u = std::numeric_limits<float>::max();
        float max_u = std::numeric_limits<float>::lowest();
        for (std::uint32_t idx : tri) {
            min_u = std::min(min_u, mesh.texcoords[usize(idx)][usize(0)]);
            max_u = std::max(max_u, mesh.texcoords[usize(idx)][usize(0)]);
        }
        if (max_u - min_u > 0.5f) ++seam_triangles;
    }
    return seam_triangles;
}

// 每种块各一段的小夹具：网格（UV + 蒙皮 + part uv2 + parts + masks）、MDLS（1 根骨骼 +
// 偏移变换/骨骼序号表）、 MDAT、MDLA0006（第一条：骨骼轨、主平移轨、混合曲线、v4
// 事件、标量曲线、事件表；第二条：trans_flag=1 的附加/主平移轨）、MDMP（shape 1 带逐顶点尾、shape 0
// 带整段尾）、MDLE。
std::vector<std::uint8_t> MdlWithAllBlocks(Marks* at = nullptr) {
    auto bytes = MdlPrefix(1);
    Mark(at, "skin_count", bytes.size() - 8);
    Mark(at, "mesh_count", bytes.size() - 4);
    Mark(at, "mesh", bytes.size());
    AppendString(bytes, "materials/a.json");
    AppendU32(bytes, 0);                                                          // flag_a
    for (float v : { 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f }) AppendFloat(bytes, v); // AABB
    AppendU32(bytes, 0x8 | 0x00800000 | 0x01000000);                              // UV + 蒙皮
    Mark(at, "vertex_size", bytes.size());
    AppendU32(bytes, 3 * 52);
    for (float x : { 0.0f, 1.0f, 0.0f }) {
        for (float v : { x, x > 0.0f ? 0.0f : 1.0f, 0.0f }) AppendFloat(bytes, v);
        for (unsigned i = 0; i < 4; ++i) AppendU32(bytes, 0); // blend indices
        for (float w : { 1.0f, 0.0f, 0.0f, 0.0f }) AppendFloat(bytes, w);
        AppendFloat(bytes, x);
        AppendFloat(bytes, 0.5f);
    }
    Mark(at, "indices_size", bytes.size());
    AppendU32(bytes, 6); // 一个 u16 三角形
    for (std::uint16_t i : { 0, 1, 2 }) AppendU16(bytes, i);
    bytes.push_back(1); // part uv2
    bytes.push_back(1);
    AppendU16(bytes, 0);
    bytes.push_back(0);
    AppendU32(bytes, 3 * 12);
    Mark(at, "part_uv2", bytes.size());
    for (unsigned i = 0; i < 3; ++i) {
        AppendFloat(bytes, 0.25f);
        AppendFloat(bytes, 0.75f);
        AppendU32(bytes, 0);
    }
    bytes.push_back(1); // parts
    Mark(at, "parts_bytes", bytes.size());
    AppendU32(bytes, 16);
    for (std::uint32_t v : { 1u, 0u, 0u, 3u }) AppendU32(bytes, v);
    Mark(at, "mask_count", bytes.size());
    AppendU32(bytes, 1); // masks
    AppendU32(bytes, 0);
    AppendU32(bytes, 0);
    AppendString(bytes, "materials/m.json");
    AppendU32(bytes, 0);
    for (const char* list : { "mask_part_ids_a", "mask_part_ids_b" }) {
        Mark(at, list, bytes.size());
        AppendU32(bytes, 1);
        AppendU32(bytes, 0);
    }

    auto mdls_end = BeginMdlBlock(bytes, "MDLS0004");
    Mark(at, "bones_num", bytes.size());
    AppendU16(bytes, 1);
    AppendU16(bytes, 0);
    AppendBone(bytes, owe::Puppet::NO_PARENT, 0.0f, 0.0f);
    AppendU16(bytes, 0);             // extras
    bytes.insert(bytes.end(), 9, 0); // metadata header
    bytes.push_back(1);              // offset transforms
    for (unsigned i = 0; i < 3; ++i) AppendFloat(bytes, 0.0f);
    AppendAffine(bytes, 0.0f, 0.0f);
    bytes.push_back(1); // bone-index table
    AppendU32(bytes, 0);
    bytes.push_back(0); // no bone depths
    FinishMdlBlock(bytes, mdls_end);

    auto mdat_end = BeginMdlBlock(bytes, "MDAT0001");
    Mark(at, "attachment_count", bytes.size());
    AppendU16(bytes, 1);
    AppendU16(bytes, 0);
    AppendString(bytes, "att");
    AppendAffine(bytes, 1.0f, 0.0f);
    FinishMdlBlock(bytes, mdat_end);

    Mark(at, "mdla_tag", bytes.size());
    Mark(at, "mdla_version", bytes.size() + 4);
    auto mdla_end = BeginMdlBlock(bytes, "MDLA0006");
    Mark(at, "mdla_end", mdla_end);
    Mark(at, "anim_num", bytes.size());
    AppendU32(bytes, 2); // animations
    AppendU32(bytes, 1); // id
    AppendU32(bytes, 0);
    AppendString(bytes, "clip");
    AppendString(bytes, "loop");
    AppendFloat(bytes, 30.0f);
    Mark(at, "anim_length", bytes.size());
    AppendU32(bytes, 1); // length
    AppendU32(bytes, 0); // flags
    Mark(at, "bone_track_count", bytes.size());
    AppendU32(bytes, 1); // bone tracks
    AppendU32(bytes, 0);
    Mark(at, "bone_track_size", bytes.size());
    AppendU32(bytes, 72);
    AppendBoneFrames(bytes, 0.0f, 0.0f);
    AppendU32(bytes, 0); // trans_flag
    Mark(at, "trans_main_size", bytes.size());
    AppendU32(bytes, 8); // AnimTransMain：length+1 个标量
    AppendFloat(bytes, 0.0f);
    AppendFloat(bytes, 1.0f);
    Mark(at, "blend_curves", bytes.size());
    bytes.push_back(1); // per-bone blend curves
    AppendU32(bytes, 0);
    Mark(at, "blend_curve_size", bytes.size());
    AppendU32(bytes, 8);
    AppendFloat(bytes, 1.0f);
    AppendFloat(bytes, 1.0f);
    bytes.push_back(1); // v4 events
    Mark(at, "v4_count", bytes.size());
    AppendU32(bytes, 1);
    AppendFloat(bytes, 0.0f);
    Mark(at, "v4_curve_count", bytes.size());
    AppendU16(bytes, 2); // curves
    AppendU16(bytes, 0); // flags
    Mark(at, "v4_curve_size", bytes.size());
    AppendU32(bytes, 8);
    AppendFloat(bytes, 0.0f);
    AppendFloat(bytes, 1.0f);
    AppendU16(bytes, 1);
    AppendU32(bytes, 8);
    AppendFloat(bytes, 1.0f);
    AppendFloat(bytes, 0.0f);
    for (float v : { -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f }) AppendFloat(bytes, v); // AABB
    bytes.push_back(1); // scalar curves
    AppendU32(bytes, 0);
    Mark(at, "scalar_curve_size", bytes.size());
    AppendU32(bytes, 4);
    AppendFloat(bytes, 0.5f);
    Mark(at, "event_count", bytes.size());
    AppendU32(bytes, 1); // events
    AppendU32(bytes, 0);
    AppendString(bytes, "{}");
    AppendU32(bytes, 2); // 第二条动画：id
    AppendU32(bytes, 0);
    AppendString(bytes, "slide");
    AppendString(bytes, "loop");
    AppendFloat(bytes, 30.0f);
    AppendU32(bytes, 1); // length
    AppendU32(bytes, 0); // flags
    AppendU32(bytes, 0); // bone tracks
    AppendU32(bytes, 1); // trans_flag：附加轨 + 主轨
    for (const char* track : { "trans_extra_size", "trans_main2_size" }) {
        Mark(at, track, bytes.size());
        AppendU32(bytes, 8);
        AppendFloat(bytes, 0.0f);
        AppendFloat(bytes, 1.0f);
        AppendU32(bytes, 0);
    }
    bytes.push_back(0); // no per-bone blend curves
    bytes.push_back(0); // no v4 events
    for (float v : { -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f }) AppendFloat(bytes, v); // AABB
    bytes.push_back(0);  // no scalar curves
    AppendU32(bytes, 0); // events
    FinishMdlBlock(bytes, mdla_end);

    auto mdmp_end = BeginMdlBlock(bytes, "MDMP0001");
    Mark(at, "mdmp_end", mdmp_end);
    Mark(at, "morph_section_count", bytes.size());
    AppendU16(bytes, 2); // section data count
    AppendFloat(bytes, 0.0f);
    AppendU16(bytes, 0);
    AppendU16(bytes, 0);
    for (std::uint32_t shape : { 1u, 0u }) {
        AppendU32(bytes, shape);
        AppendU32(bytes, 0);
        AppendString(bytes, "m");
        if (shape == 1) Mark(at, "morph_length", bytes.size());
        AppendU32(bytes, 6);
        AppendU32(bytes, 0);
        for (std::uint16_t v : { 0, 1, 2 }) AppendU16(bytes, v);
        Mark(at, shape == 1 ? "morph_vertex_trailers" : "morph_trailer", bytes.size());
        if (shape == 1)
            AppendU16(bytes, 0); // vertex trailer
        else
            bytes.insert(bytes.end(), 6, 0); // length 字节的整段尾
    }
    FinishMdlBlock(bytes, mdmp_end);

    auto mdle_end = BeginMdlBlock(bytes, "MDLE0001");
    Mark(at, "mdle_end", mdle_end);
    AppendU32(bytes, 64);
    Mark(at, "mdle_world_binds", bytes.size());
    AppendAffine(bytes, 0.0f, 0.0f);
    FinishMdlBlock(bytes, mdle_end);
    bytes.push_back(0); // trailing_nul
    Mark(at, "eof", bytes.size());
    return bytes;
}

// MDLS0002：1 根骨骼，extras 0，带逐骨骼世界绑定矩阵。
std::vector<std::uint8_t> MdlsV2WithWorldBinds(Marks* at) {
    auto bytes    = MdlPrefix();
    auto mdls_end = BeginMdlBlock(bytes, "MDLS0002");
    Mark(at, "mdls_end", mdls_end);
    AppendU16(bytes, 1);
    AppendU16(bytes, 0);
    AppendBone(bytes, owe::Puppet::NO_PARENT, 0.0f, 0.0f);
    AppendU16(bytes, 0); // extras
    bytes.push_back(1);  // has_world_binds
    Mark(at, "world_binds", bytes.size());
    AppendAffine(bytes, 0.0f, 0.0f);
    bytes.insert(bytes.end(), 8, 0);
    FinishMdlBlock(bytes, mdls_end);
    bytes.push_back(0); // trailing_nul
    return bytes;
}

// 没有 MDLS 就出现的挂点/动画/世界绑定块（读错位的典型样子）。
std::vector<std::uint8_t> MdlBlockWithoutMdls(std::string_view tag, Marks* at) {
    auto bytes = MdlPrefix();
    auto end   = BeginMdlBlock(bytes, tag);
    Mark(at, "block_end", end);
    AppendU32(bytes, 0);
    FinishMdlBlock(bytes, end);
    bytes.push_back(0); // trailing_nul
    return bytes;
}

void WriteBytes(const std::filesystem::path& file, const std::vector<std::uint8_t>& bytes) {
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
}

// 一个目录挂到 /assets 一次，反复解析其中的文件（模糊用例多，不为每个用例重建目录和 VFS）。
class MdlMount {
public:
    explicit MdlMount(const std::filesystem::path& root) {
        auto physical = owe::fs::make_physical_fs(owe::fs::ToPath(root.string()));
        if (physical.is_ok())
            m_ok = m_vfs.mount("/assets"_str, rstd::move(physical).unwrap_unchecked()).is_ok();
    }

    bool ok() const { return m_ok; }

    bool Parse(const std::string& name, owe::Services& context, owe::Mdl& mdl) {
        return owe::MdlParser::Parse(rstd::cppstd::as_str(name).unwrap(), m_vfs, mdl, &context);
    }

private:
    owe::fs::VFS m_vfs;
    bool         m_ok { false };
};

// 解析结果的内容摘要：全语料对照"正常文件解析行为不变"用，覆盖解析器写出的全部字段和 prepared()
// 的派生值。
class MdlDigest {
public:
    std::string Of(const owe::Mdl& mdl) {
        Add(mdl.header.mdlv, mdl.header.mdl_flag, mdl.header.skin_count, mdl.header.mesh_count);
        Add(mdl.mdls, mdl.mdla, mdl.mdle, mdl.mdmp);
        for (const auto& mesh : mdl.meshes) {
            Add(mesh.mat_json_files.len().to_primitive());
            for (const auto& name : mesh.mat_json_files) Text(name);
            Add(mesh.flag_a,
                mesh.has_flag_a2_one,
                mesh.flag,
                mesh.aabb_min,
                mesh.aabb_max,
                mesh.has_aabb);
            Each(mesh.positions);
            Each(mesh.normals);
            Each(mesh.tangents);
            Each(mesh.extra4);
            Each(mesh.blend_indices);
            Each(mesh.blend_weights);
            Each(mesh.texcoords);
            Each(mesh.texcoord2);
            Each(mesh.indices);
            Each(mesh.part_uv2);
            Each(mesh.part_uv2_pad);
            Add(mesh.parts.len().to_primitive());
            for (const auto& part : mesh.parts) Add(part.id, part.start, part.size);
            Add(mesh.masks.len().to_primitive());
            for (const auto& mask : mesh.masks) {
                Add(mask.leading_a);
                Text(mask.mat_json);
                Each(mask.part_ids_a);
                Each(mask.part_ids_b);
            }
        }
        Add(mdl.morph_sections.len().to_primitive());
        for (const auto& section : mdl.morph_sections) {
            Add(section.event_time, section.event_id, section.sections.len().to_primitive());
            for (const auto& data : section.sections) {
                Add(data.shape_id, data.hash);
                Text(data.tag);
                Each(data.vertices);
                Each(data.vertex_trailers);
                Each(data.trailer);
            }
        }
        Add(mdl.puppet.is_some());
        if (mdl.puppet.is_some()) Puppet(**mdl.puppet);
        char text[17];
        std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(m_hash));
        return text;
    }

private:
    void Bytes(const void* data, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < size; ++i) m_hash = (m_hash ^ p[i]) * 1099511628211ull;
    }
    template<typename... T>
    void Add(const T&... values) {
        (Bytes(&values, sizeof(values)), ...);
    }
    void Text(const String& text) {
        auto view = rstd::cppstd::as_string_view(text.as_str());
        Add(view.size());
        Bytes(view.data(), view.size());
    }
    template<typename T>
    void Each(const Vec<T>& values) {
        Add(values.len().to_primitive());
        for (const auto& value : values) Add(value);
    }
    void Matrix(const Eigen::Affine3f& m) { Bytes(m.matrix().data(), sizeof(float) * 16); }
    void Frames(const Vec<owe::Puppet::BoneFrame>& frames) {
        Add(frames.len().to_primitive());
        for (const auto& f : frames) {
            for (float v : f.position) Add(v);
            for (float v : f.angle) Add(v);
            for (float v : f.scale) Add(v);
        }
    }
    void Curves(const Vec<owe::Puppet::BoneFrameCurve>& curves) {
        Add(curves.len().to_primitive());
        for (const auto& c : curves) Each(c.values);
    }
    void Puppet(const owe::Puppet& puppet) {
        Add(puppet.bones.len().to_primitive());
        for (const auto& b : puppet.bones) {
            Text(b.name);
            Text(b.simulation_json);
            Add(b.sim_type, b.bind_parent, b.anim_parent, b.file_parent);
            Add(b.has_file_skin_pivot, b.has_file_world_bind);
            Matrix(b.local_bind);
            Matrix(b.world_bind);
            Matrix(b.file_world_bind);
            Bytes(b.file_skin_mat.data(), sizeof(float) * 16);
            for (float v : b.file_skin_pivot) Add(v);
            for (float v : b.vertex_centroid_offset) Add(v);
        }
        Add(puppet.attachments.len().to_primitive());
        for (const auto& a : puppet.attachments) {
            Add(a.bone_index);
            Text(a.name);
            Matrix(a.local_xform);
            Matrix(a.bind_xform);
        }
        Add(puppet.anims.len().to_primitive());
        for (const auto& anim : puppet.anims) {
            Add(anim.id, anim.unk_after_id, anim.fps, anim.length, anim.flags, anim.mode);
            Text(anim.name);
            Add(anim.bone_tracks.len().to_primitive(), anim.controller_tracks.len().to_primitive());
            for (const auto& t : anim.bone_tracks) {
                Add(t.bone_index, t.unk);
                Frames(t.frames);
            }
            for (const auto& t : anim.controller_tracks) {
                Add(t.bone_index);
                Frames(t.frames);
            }
            Add(anim.trans.is_some());
            if (anim.trans.is_some()) {
                Each((*anim.trans).extra_track);
                Each((*anim.trans).main_track);
                Add((*anim.trans).tail_tracks.len().to_primitive());
                for (const auto& t : (*anim.trans).tail_tracks) Each(t);
            }
            Curves(anim.blend_curves);
            Add(anim.v4_events.len().to_primitive());
            for (const auto& ev : anim.v4_events) {
                Add(ev.time, ev.flags, ev.curves.len().to_primitive());
                for (const auto& c : ev.curves) {
                    Add(c.id);
                    Each(c.values);
                }
            }
            Add(anim.aabb_min, anim.aabb_max, anim.has_aabb);
            Curves(anim.scalar_curves);
            Add(anim.events.len().to_primitive());
            for (const auto& ev : anim.events) {
                Add(ev.time_value);
                Text(ev.event_json);
            }
        }
        Add(puppet.ik_controllers.len().to_primitive(), puppet.ik_nodes.len().to_primitive());
        Add(puppet.ik_chains.len().to_primitive());
    }

    std::uint64_t m_hash { 1469598103934665603ull };
};

std::string JsonEscape(std::string_view text) {
    std::string out;
    for (char c : text) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(static_cast<unsigned char>(c) < 0x20 ? ' ' : c);
    }
    return out;
}

} // namespace

TEST(MdlParser, AcceptsKnownEmptyMdlsMetadata) {
    auto bytes = MdlPrefix();
    AppendEmptyMdls(bytes);
    owe::Services context;
    EXPECT_TRUE(ParseMdlBytes(bytes, context));
    EXPECT_FALSE(context.failed);
}

TEST(MdlParser, DistinguishesMissingFileFromParseFailure) {
    owe::fs::VFS vfs;
    owe::Mdl     mdl;
    bool         missing = false;
    EXPECT_FALSE(owe::MdlParser::Parse("missing-puppet.mdl"_str, vfs, mdl, nullptr, &missing));
    EXPECT_TRUE(missing);
}

TEST(MdlParser, RejectsTruncatedMdlsIkControllerTable) {
    auto bytes = MdlPrefix();
    AppendEmptyMdls(bytes, 8);
    owe::Services context;
    EXPECT_FALSE(ParseMdlBytes(bytes, context));
    EXPECT_TRUE(context.failed);
    EXPECT_TRUE(HasDiagnostic(context, "fixture.mdl"));
    EXPECT_TRUE(HasDiagnostic(context, "truncated MDLS IK controller table"));
}

TEST(MdlParser, ParsesSupportedIkRigAndControllerTracks) {
    auto                         bytes = MdlWithIkRig();
    owe::Services                context;
    owe::Mdl                     mdl;
    EXPECT_TRUE(ParseMdlBytes(bytes, context, &mdl));
    EXPECT_FALSE(context.failed);

    ASSERT_TRUE(mdl.puppet.is_some());
    const auto& puppet = **mdl.puppet;
    ASSERT_EQ(puppet.ik_controllers.len(), usize(2));
    EXPECT_EQ(puppet.ik_controllers[usize(0)].bone_index, 2u);
    EXPECT_EQ(puppet.ik_controllers[usize(0)].type, 1u);
    EXPECT_FLOAT_EQ(puppet.ik_controllers[usize(0)].bind_xform.translation().y(), 4.0f);
    EXPECT_EQ(puppet.ik_controllers[usize(1)].bone_index, 2u);
    EXPECT_EQ(puppet.ik_controllers[usize(1)].type, 0u);
    EXPECT_FLOAT_EQ(puppet.ik_controllers[usize(1)].bind_xform.translation().x(), 5.0f);

    ASSERT_EQ(puppet.ik_nodes.len(), usize(3));
    EXPECT_FLOAT_EQ(puppet.ik_nodes[usize(1)].length, 2.0f);
    EXPECT_FLOAT_EQ(puppet.ik_nodes[usize(2)].length, 3.0f);
    ASSERT_EQ(puppet.ik_nodes[usize(0)].children.len(), usize(1));
    EXPECT_EQ(puppet.ik_nodes[usize(0)].children[usize()].bone_index, 1u);
    ASSERT_EQ(puppet.ik_nodes[usize(1)].children.len(), usize(1));
    EXPECT_EQ(puppet.ik_nodes[usize(1)].children[usize()].bone_index, 2u);

    ASSERT_EQ(puppet.ik_chains.len(), usize(1));
    const auto& chain = puppet.ik_chains[usize()];
    EXPECT_EQ(chain.start_bone, 0u);
    EXPECT_EQ(chain.target_controller_index, 1u);
    EXPECT_EQ(chain.end_bone, 2u);
    EXPECT_FLOAT_EQ(chain.length, 5.0f);
    ASSERT_EQ(chain.bones.len(), usize(3));
    EXPECT_EQ(chain.bones[usize(0)], 0u);
    EXPECT_EQ(chain.bones[usize(1)], 1u);
    EXPECT_EQ(chain.bones[usize(2)], 2u);

    ASSERT_EQ(puppet.anims.len(), usize(1));
    const auto& animation = puppet.anims[usize()];
    EXPECT_TRUE(animation.trans.is_none());
    ASSERT_EQ(animation.controller_tracks.len(), usize(2));
    ASSERT_EQ(animation.controller_tracks[usize(0)].frames.len(), usize(2));
    EXPECT_FLOAT_EQ(animation.controller_tracks[usize(0)].frames[usize()].position.y(), 4.0f);
    ASSERT_EQ(animation.controller_tracks[usize(1)].frames.len(), usize(2));
    EXPECT_FLOAT_EQ(animation.controller_tracks[usize(1)].frames[usize()].position.x(), 5.0f);
}

TEST(MdlParser, RejectsNonFiniteIkBoneLength) {
    auto                         bytes = MdlWithIkRig(std::numeric_limits<float>::quiet_NaN());
    owe::Services                context;
    EXPECT_FALSE(ParseMdlBytes(bytes, context));
    EXPECT_TRUE(context.failed);
    EXPECT_TRUE(HasDiagnostic(context, "invalid MDLS IK bone length"));
}

TEST(MdlParser, RejectsInvalidUtf8MaterialName) {
    auto bytes = MdlPrefix(1);
    bytes.insert(bytes.end(), { 0xff, 0 });
    bytes.insert(bytes.end(), 12, 0); // 网格其余定长字段，让网格数先通过剩余字节核对
    owe::Services context;
    EXPECT_FALSE(ParseMdlBytes(bytes, context));
    EXPECT_TRUE(context.failed);
    EXPECT_TRUE(HasDiagnostic(context, "invalid UTF-8 in material name"));
}

TEST(MdlParser, BoundsBoneNameToMdlsBlock) {
    auto bytes     = MdlPrefix();
    auto end_field = BeginMdlBlock(bytes, "MDLS0004");
    AppendU16(bytes, 1);
    AppendU16(bytes, 0);
    bytes.insert(bytes.end(), 78, 'b'); // 一根骨骼的最小字节数，名字一直不结束
    FinishMdlBlock(bytes, end_field);
    bytes.push_back(0); // outside the declared MDLS block
    owe::Services context;
    EXPECT_FALSE(ParseMdlBytes(bytes, context));
    EXPECT_TRUE(context.failed);
    EXPECT_TRUE(HasDiagnostic(context, "unterminated bone name"));
    EXPECT_TRUE(HasDiagnostic(context, "offset=38, boundary=116"));
}

TEST(MdlParser, PropagatesInvalidUtf8PlayMode) {
    auto                         bytes = MdlWithPlayMode(std::string_view("\xff", 1), true);
    owe::Services                context;
    EXPECT_FALSE(ParseMdlBytes(bytes, context));
    EXPECT_TRUE(context.failed);
    EXPECT_TRUE(HasDiagnostic(context, "invalid UTF-8 in animation play_mode"));
}

TEST(MdlParser, BoundsPlayModeToMdlaBlock) {
    auto bytes =
        MdlWithPlayMode("loop_loop_loop_loop", false); // 名字 + play_mode 撑满一条动画的最小字节数
    owe::Services context;
    EXPECT_FALSE(ParseMdlBytes(bytes, context));
    EXPECT_TRUE(context.failed);
    EXPECT_TRUE(HasDiagnostic(context, "unterminated animation play_mode"));
}

// flags 0x401（语料里唯一出现的非零值）：读掉源动画引用尾块，下一条动画和事件表不跑偏。
// flags 0x2（未知位）：原样保留，不读尾块，不拒绝。
TEST(MdlParser, ReadsMdlaAnimationFlagsAndSourceReference) {
    for (std::uint32_t flags : { 0x401u, 0x2u }) {
        auto                         bytes = MdlaV6WithFirstFlags(flags);
        owe::Services                context;
        owe::Mdl                     mdl;
        EXPECT_TRUE(ParseMdlBytes(bytes, context, &mdl)) << flags;
        EXPECT_FALSE(context.failed) << flags;
        ASSERT_TRUE(mdl.puppet.is_some());
        const auto& anims = (**mdl.puppet).anims;
        ASSERT_EQ(anims.len(), usize(2)) << flags;
        EXPECT_EQ(anims[usize(0)].flags, flags);
        ASSERT_EQ(anims[usize(0)].events.len(), usize(1)) << flags;
        EXPECT_EQ(anims[usize(1)].id, 47) << flags;
        EXPECT_EQ(anims[usize(1)].name.as_str(), "clip"_str) << flags;
        EXPECT_EQ(anims[usize(1)].events.len(), usize(1)) << flags;
    }
}

TEST(MdlParser, RejectsUnsupportedPlayModeWithoutAssertion) {
    auto                         bytes = MdlWithPlayMode("unknown", true);
    owe::Services                context;
    EXPECT_FALSE(ParseMdlBytes(bytes, context));
    EXPECT_TRUE(context.failed);
    EXPECT_TRUE(HasDiagnostic(context, "unsupported animation play_mode"));
}

TEST(Puppet, ArcOwnedLayerExposesBorrowedTransforms) {
    auto              puppet = Arc<owe::Puppet>::make();
    owe::Puppet::Bone bone;
    bone.name = String::make("root"_str);
    puppet->bones.push(rstd::move(bone));
    puppet->prepared();

    owe::PuppetLayer layer(puppet.clone(), nullptr);
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer> {});

    EXPECT_EQ(layer.boneIndex("root"_str), 1u);
    EXPECT_EQ(layer.boneIndex("missing"_str), 0u);
    EXPECT_TRUE(layer.boneTransform(0u, 0.0).is_none());
    auto transform = layer.boneTransform(1u, 0.0);
    ASSERT_TRUE(transform.is_some());
    EXPECT_TRUE(transform->matrix().isApprox(Eigen::Matrix4f::Identity()));
}

TEST(Puppet, SamplesTextureChannelBlendMapFromAnimationPlayback) {
    auto  puppet     = Arc<owe::Puppet>::make();
    auto& animation  = puppet->anims.emplace_back();
    animation.id     = 781;
    animation.name   = String::make("Arona Drool"_str);
    animation.mode   = owe::Puppet::PlayMode::Single;
    animation.fps    = 1.0f;
    animation.length = 2;
    auto& channels   = animation.trans.insert(owe::Puppet::AnimTrans {});
    channels.main_track.push(0.0f);
    channels.main_track.push(1.0f);
    channels.main_track.push(0.0f);
    auto& second = channels.tail_tracks.emplace_back();
    second.push(1.0f);
    second.push(0.5f);
    second.push(0.0f);
    puppet->prepared();

    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored {
        .id      = 781,
        .visible = true,
        .name    = String::make("Arona Drool"_str),
    };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
    ASSERT_EQ(layer.AnimationPlaybacks().len(), usize(1));
    layer.AnimationPlaybacks()[usize()]->SetFrame(i32(1));
    layer.AnimationPlaybacks()[usize()]->Pause();

    const auto blend_map = layer.TextureChannelBlendMap(0.0);
    ASSERT_EQ(blend_map.len(), usize(4));
    EXPECT_FLOAT_EQ(blend_map[usize()], 1.0f);
    EXPECT_FLOAT_EQ(blend_map[usize(1)], 0.5f);
    EXPECT_FLOAT_EQ(blend_map[usize(2)], 0.0f);
    EXPECT_FLOAT_EQ(blend_map[usize(3)], 0.0f);
}

TEST(MdlMesh, KeepsPuppetPositionsInMdlLocalSpace) {
    owe::Mdl::Mesh source;
    source.positions.push(array<float, 3> { 244.0f, 349.5f, 0.0f });
    source.texcoords.push(array<float, 2> { 0.25f, 0.75f });
    source.indices.push(array<std::uint32_t, 3> { 0u, 0u, 0u });

    owe::SceneMesh::Submesh submesh;
    owe::MdlParser::GenMeshFromMdl(submesh, source);

    ASSERT_EQ(submesh.vertex_arrays.size(), 1u);
    const auto& vertices = submesh.vertex_arrays.front();
    ASSERT_NE(vertices.Data(), nullptr);
    EXPECT_FLOAT_EQ(vertices.Data()[0], 244.0f);
    EXPECT_FLOAT_EQ(vertices.Data()[1], 349.5f);
    EXPECT_FLOAT_EQ(vertices.Data()[2], 0.0f);
}

TEST(MdlMesh, FindsMeshByNormalizedMaterialReference) {
    owe::Mdl mdl;
    mdl.meshes.push(owe::Mdl::Mesh {});
    mdl.meshes.push(owe::Mdl::Mesh {});
    mdl.meshes[usize()].mat_json_files.push(String::make("materials/main.json"_str));
    mdl.meshes[usize(1)].mat_json_files.push(String::make("overlay"_str));

    auto main = owe::MdlParser::FindMeshByMaterial(mdl, "materials/main"_str);
    ASSERT_TRUE(main.is_some());
    EXPECT_EQ(*main, usize());

    auto overlay = owe::MdlParser::FindMeshByMaterial(mdl, "materials/overlay.json"_str);
    ASSERT_TRUE(overlay.is_some());
    EXPECT_EQ(*overlay, usize(1));
    EXPECT_TRUE(owe::MdlParser::FindMeshByMaterial(mdl, "missing"_str).is_none());
}

TEST(MdlMesh, Mdlv23LargeStaticMeshUsesUint32GlobalIndices) {
    const std::filesystem::path pkg_path =
        std::filesystem::path(WAYWALLEN_WORKSHOP_DIR) / "3557068717" / "scene.pkg";
    if (! std::filesystem::exists(pkg_path)) {
        GTEST_SKIP() << "workshop 3557068717 is not available";
    }

    owe::fs::VFS vfs;
    auto         assets_fs = owe::fs::make_physical_fs(owe::fs::ToPath(WAYWALLEN_ASSETS_DIR));
    if (assets_fs.is_ok()) {
        ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets_fs).unwrap_unchecked()).is_ok());
    }
    auto pkg_fs = owe::fs::WPPkgFs::open(owe::fs::ToPath(pkg_path.string()));
    ASSERT_TRUE(pkg_fs.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg_fs->mount_handle()).is_ok());

    owe::Mdl mdl;
    ASSERT_TRUE(owe::MdlParser::Parse("models/球体01/球体01.mdl"_str, vfs, mdl, nullptr));
    ASSERT_FALSE(mdl.meshes.is_empty());

    const auto& mesh = mdl.meshes[usize()];
    ASSERT_EQ(mdl.header.mdlv, 23);
    ASSERT_EQ(mesh.positions.len(), usize(520192));
    ASSERT_EQ(mesh.texcoords.len(), mesh.positions.len());
    ASSERT_EQ(mesh.indices.len(), usize(260096));
    ASSERT_LT(MaxMeshIndex(mesh), mesh.positions.len().to_primitive());
    EXPECT_EQ(mesh.indices[usize(0)], (array<std::uint32_t, 3> { 0u, 1u, 2u }));
    EXPECT_EQ(mesh.indices[usize(1)], (array<std::uint32_t, 3> { 0u, 2u, 3u }));
    EXPECT_EQ(mesh.indices[mesh.indices.len() - usize(1)],
              (array<std::uint32_t, 3> { 520188u, 520190u, 520191u }));
    EXPECT_EQ(CountUvSeamTriangles(mesh), 0u);

    owe::SceneMesh::Submesh submesh;
    owe::MdlParser::GenMeshFromMdl(submesh, mesh);
    ASSERT_EQ(submesh.vertex_arrays.size(), 1u);
    ASSERT_EQ(submesh.index_arrays.size(), 1u);
    EXPECT_TRUE(submesh.draw_ranges.empty());

    const auto& index_array = submesh.index_arrays.front();
    ASSERT_EQ(index_array.DataCount(), rstd::usize(780288));
    EXPECT_EQ(index_array.Data()[0], 0u);
    EXPECT_EQ(index_array.Data()[1], 1u);
    EXPECT_EQ(index_array.Data()[2], 2u);
    EXPECT_EQ(index_array.Data()[780285], 520188u);
    EXPECT_EQ(index_array.Data()[780286], 520190u);
    EXPECT_EQ(index_array.Data()[780287], 520191u);
}

TEST(MdlMesh, Mdlv23ReadsPerMeshMaterialSkins) {
    const std::filesystem::path pkg_path =
        std::filesystem::path(WAYWALLEN_WORKSHOP_DIR) / "1979606285" / "scene.pkg";
    if (! std::filesystem::exists(pkg_path)) {
        GTEST_SKIP() << "workshop 1979606285 is not available";
    }

    owe::fs::VFS vfs;
    auto         assets_fs = owe::fs::make_physical_fs(owe::fs::ToPath(WAYWALLEN_ASSETS_DIR));
    if (assets_fs.is_ok()) {
        ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets_fs).unwrap_unchecked()).is_ok());
    }
    auto pkg_fs = owe::fs::WPPkgFs::open(owe::fs::ToPath(pkg_path.string()));
    ASSERT_TRUE(pkg_fs.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg_fs->mount_handle()).is_ok());

    owe::Mdl mdl;
    ASSERT_TRUE(owe::MdlParser::Parse("models/prism/prism.mdl"_str, vfs, mdl, nullptr));
    ASSERT_EQ(mdl.header.mdlv, 23);
    ASSERT_EQ(mdl.header.skin_count, 2u);
    ASSERT_EQ(mdl.header.mesh_count, 1u);
    ASSERT_EQ(mdl.meshes.len(), usize(1));

    const auto& mesh = mdl.meshes[usize()];
    ASSERT_EQ(mesh.mat_json_files.len(), usize(2));
    EXPECT_EQ(mesh.mat_json_files[usize()].as_str(), "materials/prism/prism.json"_str);
    EXPECT_EQ(mesh.mat_json_files[usize(1)].as_str(), "materials/prism/prism_main.json"_str);
    EXPECT_EQ(mesh.positions.len(), usize(60));
    EXPECT_EQ(mesh.indices.len(), usize(32));
}

TEST(MdlPuppet, Mdlv23ReadsMultiCurveMorphEvents) {
    const std::filesystem::path pkg_path =
        std::filesystem::path(WAYWALLEN_WORKSHOP_DIR) / "3686252018" / "scene.pkg";
    if (! std::filesystem::exists(pkg_path)) {
        GTEST_SKIP() << "workshop 3686252018 is not available";
    }

    owe::fs::VFS vfs;
    auto         assets_fs = owe::fs::make_physical_fs(owe::fs::ToPath(WAYWALLEN_ASSETS_DIR));
    if (assets_fs.is_ok()) {
        ASSERT_TRUE(vfs.mount("/assets"_str, std::move(assets_fs).unwrap_unchecked()).is_ok());
    }
    auto pkg_fs = owe::fs::WPPkgFs::open(owe::fs::ToPath(pkg_path.string()));
    ASSERT_TRUE(pkg_fs.is_ok());
    ASSERT_TRUE(vfs.mount("/assets"_str, pkg_fs->mount_handle()).is_ok());

    owe::Mdl mdl;
    ASSERT_TRUE(owe::MdlParser::Parse("models/sheet_puppet.mdl"_str, vfs, mdl, nullptr));
    ASSERT_EQ(mdl.mdla, 6);
    ASSERT_TRUE(mdl.puppet.is_some());

    const auto& anims = (*mdl.puppet)->anims;
    ASSERT_EQ(anims.len(), usize(17));
    const auto& left_eye = anims[usize()];
    ASSERT_EQ(left_eye.name.as_str(), "Left eye"_str);
    ASSERT_EQ(left_eye.v4_events.len(), usize(1));

    const auto& event = left_eye.v4_events[usize()];
    EXPECT_EQ(event.flags, 0);
    ASSERT_EQ(event.curves.len(), usize(6));
    for (usize i {}; i < event.curves.len(); ++i) {
        const auto& curve = event.curves[i];
        EXPECT_EQ(curve.id, i.to_primitive());
        ASSERT_EQ(curve.values.len(), usize(211));
        EXPECT_FLOAT_EQ(curve.values[usize()], 1.0f);
    }

    ASSERT_EQ(mdl.morph_sections.len(), usize(1));
    EXPECT_FLOAT_EQ(mdl.morph_sections[usize()].event_time, event.time);
    EXPECT_EQ(mdl.morph_sections[usize()].sections.len(), event.curves.len());
}

TEST(MdlParser, ParsesFixtureWithEveryBlock) {
    owe::Services context;
    owe::Mdl      mdl;
    ASSERT_TRUE(ParseMdlBytes(MdlWithAllBlocks(), context, &mdl));
    EXPECT_FALSE(context.failed);
    ASSERT_EQ(mdl.meshes.len(), usize(1));
    const auto& mesh = mdl.meshes[usize()];
    EXPECT_EQ(mesh.positions.len(), usize(3));
    EXPECT_EQ(mesh.indices.len(), usize(1));
    EXPECT_EQ(mesh.part_uv2.len(), usize(3));
    EXPECT_EQ(mesh.part_uv2_pad.len(), usize(3));
    EXPECT_EQ(mesh.parts.len(), usize(1));
    ASSERT_EQ(mesh.masks.len(), usize(1));
    EXPECT_EQ(mesh.masks[usize()].part_ids_b.len(), usize(1));
    ASSERT_TRUE(mdl.puppet.is_some());
    const auto& puppet = **mdl.puppet;
    EXPECT_EQ(puppet.bones.len(), usize(1));
    EXPECT_EQ(puppet.attachments.len(), usize(1));
    ASSERT_EQ(puppet.anims.len(), usize(2));
    const auto& anim = puppet.anims[usize()];
    EXPECT_EQ(anim.bone_tracks.len(), usize(1));
    EXPECT_TRUE(anim.trans.is_some());
    EXPECT_EQ(anim.blend_curves.len(), usize(1));
    ASSERT_EQ(anim.v4_events.len(), usize(1));
    EXPECT_EQ(anim.v4_events[usize()].curves.len(), usize(2));
    EXPECT_EQ(anim.scalar_curves.len(), usize(1));
    EXPECT_EQ(anim.events.len(), usize(1));
    const auto& slide = puppet.anims[usize(1)];
    ASSERT_TRUE(slide.trans.is_some());
    EXPECT_EQ((*slide.trans).extra_track.len(), usize(2));
    EXPECT_EQ((*slide.trans).main_track.len(), usize(2));
    ASSERT_EQ(mdl.morph_sections.len(), usize(1));
    const auto& sections = mdl.morph_sections[usize()].sections;
    ASSERT_EQ(sections.len(), usize(2));
    EXPECT_EQ(sections[usize(0)].vertex_trailers.len(), usize(1));
    EXPECT_EQ(sections[usize(1)].trailer.len(), usize(6));
    EXPECT_EQ(mdl.mdle, 1);
    EXPECT_TRUE(puppet.bones[usize()].has_file_world_bind);
}

namespace
{

// 计数/长度字段撑大、或块边界收紧到记录之前的文件：解析失败，诊断里指名被截断的字段和核对点偏移
// （同名字段靠偏移区分位置）。哪处核对被删掉，对应用例要么报成别的字段/偏移，要么按巨大计数分配而崩溃。
struct FieldPatch {
    const char*   at;    // 被改写字段的标记
    unsigned      width; // 字节数
    std::uint32_t value; // 写入值；relative_to 非空时再加上该标记的位置
    const char*   relative_to = nullptr;
};

struct InflationCase {
    std::vector<std::uint8_t> (*fixture)(Marks*);
    std::vector<FieldPatch> patches;
    const char*             reason;   // 诊断里的原因
    const char*             check_at; // 期望的 offset = 该标记位置 + check_delta
    std::size_t             check_delta = 0;
    const char*             truncate_at = nullptr; // 非空：文件截断到该标记处
};

std::vector<std::uint8_t> IkRig(Marks* at) { return MdlWithIkRig(3.0f, at); }
std::vector<std::uint8_t> MdatWithoutMdls(Marks* at) { return MdlBlockWithoutMdls("MDAT0001", at); }
std::vector<std::uint8_t> MdlaWithoutMdls(Marks* at) { return MdlBlockWithoutMdls("MDLA0001", at); }
std::vector<std::uint8_t> MdleWithoutMdls(Marks* at) { return MdlBlockWithoutMdls("MDLE0001", at); }

// clang-format off
const InflationCase kInflationCases[] = {
    { MdlWithAllBlocks, { { "skin_count", 4, 0x7FFFFFFFu } }, "truncated mesh material names", "mesh" },
    { MdlWithAllBlocks, { { "mesh_count", 4, 0x7FFFFFFFu } }, "truncated meshes", "mesh" },
    { MdlWithAllBlocks, { { "vertex_size", 4, 52u * 82595524u } }, "truncated mesh vertices", "vertex_size", 4 },
    { MdlWithAllBlocks, { { "indices_size", 4, 6u * 715827882u } }, "truncated mesh indices", "indices_size", 4 },
    // part uv2 条数与顶点数绑定（payload 须等于 12*顶点数），只能靠截断触发
    { MdlWithAllBlocks, {}, "truncated mesh part uv2", "part_uv2", 0, "part_uv2" },
    { MdlWithAllBlocks, { { "parts_bytes", 4, 16u * 268435455u } }, "truncated mesh parts", "parts_bytes", 4 },
    { MdlWithAllBlocks, { { "mask_count", 4, 0xFFFFFFFFu } }, "truncated mesh masks", "mask_count", 4 },
    { MdlWithAllBlocks, { { "mask_part_ids_a", 4, 0xFFFFFFFFu } }, "truncated mesh mask part ids", "mask_part_ids_a", 4 },
    { MdlWithAllBlocks, { { "mask_part_ids_b", 4, 0xFFFFFFFFu } }, "truncated mesh mask part ids", "mask_part_ids_b", 4 },
    { MdlWithAllBlocks, { { "bones_num", 2, 0xFFFFu } }, "truncated MDLS bones", "bones_num", 4 },
    { MdlWithAllBlocks, { { "attachment_count", 2, 0xFFFFu } }, "truncated MDAT attachments", "attachment_count", 2 },
    { MdlWithAllBlocks, { { "mdla_version", 1, 'x' } }, "invalid block version tag", "mdla_tag" },
    { MdlWithAllBlocks, { { "anim_num", 4, 0xFFFFFFFFu } }, "truncated MDLA animations", "anim_num", 4 },
    { MdlWithAllBlocks, { { "bone_track_count", 4, 0xFFFFFFFFu } }, "truncated MDLA bone tracks", "bone_track_count", 4 },
    { MdlWithAllBlocks, { { "bone_track_size", 4, 36u * 119304647u } }, "truncated MDLA bone track frames", "bone_track_size", 4 },
    // 主平移轨长度须等于 (length+1)*4，动画长度一起撑大
    { MdlWithAllBlocks, { { "anim_length", 4, 0x3FFFFFFEu }, { "trans_main_size", 4, 0xFFFFFFFCu } },
      "truncated MDLA translation track", "trans_main_size", 4 },
    { MdlWithAllBlocks, { { "mdla_end", 4, 1, "blend_curves" } }, "truncated MDLA bone curves", "blend_curves", 1 },
    { MdlWithAllBlocks, { { "blend_curve_size", 4, 0xFFFFFFFCu } }, "truncated MDLA bone curve values", "blend_curve_size", 4 },
    { MdlWithAllBlocks, { { "v4_count", 4, 0xFFFFFFFFu } }, "truncated MDLA v4 events", "v4_count", 4 },
    { MdlWithAllBlocks, { { "v4_curve_count", 2, 0xFFFFu } }, "truncated MDLA v4 event curves", "v4_curve_count", 4 },
    { MdlWithAllBlocks, { { "v4_curve_size", 4, 0xFFFFFFFCu } }, "truncated MDLA v4 event curve values", "v4_curve_size", 4 },
    { MdlWithAllBlocks, { { "scalar_curve_size", 4, 0xFFFFFFFCu } }, "truncated MDLA bone curve values", "scalar_curve_size", 4 },
    { MdlWithAllBlocks, { { "event_count", 4, 0xFFFFFFFFu } }, "truncated animation events", "event_count", 4 },
    { MdlWithAllBlocks, { { "trans_extra_size", 4, 0xFFFFFFFCu } }, "truncated MDLA translation extra track", "trans_extra_size", 4 },
    { MdlWithAllBlocks, { { "trans_main2_size", 4, 0xFFFFFFFCu } }, "truncated MDLA translation track", "trans_main2_size", 4 },
    { MdlWithAllBlocks, { { "morph_section_count", 2, 0xFFFFu } }, "truncated MDMP section data", "morph_section_count", 10 },
    { MdlWithAllBlocks, { { "morph_length", 4, 0xFFFFFFFCu } }, "truncated MDMP vertices", "morph_length", 8 },
    // 只留第一段，段表核对（每段至少 17 字节）才不会先于逐顶点尾触发
    { MdlWithAllBlocks, { { "morph_section_count", 2, 1 }, { "mdmp_end", 4, 0, "morph_vertex_trailers" } },
      "truncated MDMP vertex trailers", "morph_vertex_trailers" },
    { MdlWithAllBlocks, { { "mdmp_end", 4, 0, "morph_trailer" } }, "truncated MDMP trailer", "morph_trailer" },
    { MdlWithAllBlocks, { { "mdle_end", 4, 0, "mdle_world_binds" } }, "truncated MDLE world binds", "mdle_world_binds" },
    { MdlWithAllBlocks, { { "mdle_end", 4, 100, "eof" } }, "invalid MDLE end_offset", "mdle_end", 4 },
    { IkRig, { { "ik_child_count", 2, 0xFFFFu } }, "truncated MDLS IK child table", "ik_child_count", 2 },
    { IkRig, { { "mdls_end", 4, 4, "ik_lengths" } }, "truncated MDLS IK bone lengths", "ik_lengths" },
    { IkRig, { { "mdls_end", 4, 4, "ik_chain_path" } }, "truncated MDLS IK chain path", "ik_chain_path" },
    // 控制器轨长度须等于 (length+1)*36，动画长度一起撑大
    { IkRig, { { "anim_length", 4, 119304646u }, { "controller_track_size", 4, 0xFFFFFFFCu } },
      "truncated MDLA IK controller track", "controller_track_size", 4 },
    { MdlsV2WithWorldBinds, { { "mdls_end", 4, 0, "world_binds" } }, "truncated MDLS world binds", "world_binds" },
    { MdatWithoutMdls, {}, "MDAT block without MDLS", "block_end" },
    { MdlaWithoutMdls, {}, "MDLA block without MDLS", "block_end" },
    { MdleWithoutMdls, {}, "MDLE block without MDLS", "block_end" },
};
// clang-format on

} // namespace

TEST(MdlParser, ReportsInflatedCountByFieldAndOffset) {
    for (const auto& c : kInflationCases) {
        Marks at;
        auto  bytes = c.fixture(&at);
        for (const auto& p : c.patches) {
            const auto value =
                p.value + (p.relative_to ? static_cast<std::uint32_t>(at.at(p.relative_to)) : 0u);
            for (unsigned i = 0; i < p.width; ++i)
                bytes.at(at.at(p.at) + i) = static_cast<std::uint8_t>(value >> (8 * i));
        }
        if (c.truncate_at) bytes.resize(at.at(c.truncate_at));
        const auto expected = std::string(c.reason) +
                              " (offset=" + std::to_string(at.at(c.check_at) + c.check_delta) + ",";
        SCOPED_TRACE(expected);
        owe::Services context;
        EXPECT_FALSE(ParseMdlBytes(bytes, context));
        EXPECT_TRUE(HasDiagnostic(context, expected))
            << (context.diagnostics.empty() ? std::string("<no diagnostic>")
                                            : std::string(context.diagnostics.front()));
    }
}

static auto MakeReplacementPuppet() -> Arc<owe::Puppet> {
    auto  puppet                      = Arc<owe::Puppet>::make();
    auto& bone                        = puppet->bones.emplace_back();
    bone.local_bind.translation().x() = 100.0f;
    auto& reference             = bone.animation_reference.insert(Eigen::Affine3f::Identity());
    reference.translation().x() = 4.0f;
    for (int id : { 1, 2 }) {
        auto& animation  = puppet->anims.emplace_back();
        animation.id     = id;
        animation.fps    = 1.0;
        animation.length = 1;
        animation.mode   = owe::Puppet::PlayMode::Single;
        auto& track      = animation.bone_tracks.emplace_back();
        for (int frame : { 0, 1 }) {
            track.frames.push(owe::Puppet::BoneFrame {
                .position =
                    Eigen::Vector3f(static_cast<float>(id * 20 - 10 + frame * 10), 0.0f, 0.0f),
                .angle = Eigen::Vector3f::Zero(),
                .scale = Eigen::Vector3f::Ones(),
            });
        }
    }
    puppet->prepared();
    return puppet;
}

TEST(Puppet, ZeroLengthClipsSampleTheirOnlyFrameInEveryMode) {
    for (auto mode : { owe::Puppet::PlayMode::Loop,
                       owe::Puppet::PlayMode::Mirror,
                       owe::Puppet::PlayMode::Single }) {
        auto  puppet     = MakeReplacementPuppet();
        auto& animation  = puppet->anims[usize()];
        animation.mode   = mode;
        animation.length = 0;
        animation.bone_tracks[usize()].frames.truncate(usize(1));
        puppet->prepared();
        for (double time : { -1.0, 0.0, 0.25, 10.0 }) {
            auto       current = time;
            const auto sample  = animation.getInterpolationInfo(&current);
            EXPECT_EQ(sample.frame_a, usize());
            EXPECT_EQ(sample.frame_b, usize());
            EXPECT_DOUBLE_EQ(sample.t, 0.0);
            EXPECT_DOUBLE_EQ(current, 0.0);
        }
        owe::PuppetLayer                 layer(puppet.clone(), nullptr);
        owe::PuppetLayer::AnimationLayer authored { .id = 1 };
        layer.prepared(
            slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
        EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(), 10.0f);
        animation.bone_tracks.clear();
        EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(), 4.0f);
    }
}

TEST(Puppet, NonzeroClipsKeepLoopMirrorAndSingleEndpoints) {
    auto  puppet    = MakeReplacementPuppet();
    auto& animation = puppet->anims[usize()];
    for (auto mode : { owe::Puppet::PlayMode::Loop,
                       owe::Puppet::PlayMode::Mirror,
                       owe::Puppet::PlayMode::Single }) {
        animation.mode = mode;
        double current = 0.25;
        auto   sample  = animation.getInterpolationInfo(&current);
        EXPECT_EQ(sample.frame_a, usize());
        EXPECT_EQ(sample.frame_b, usize(1));
        EXPECT_DOUBLE_EQ(sample.t, 0.25);
        current = 1.0;
        sample  = animation.getInterpolationInfo(&current);
        if (mode == owe::Puppet::PlayMode::Loop) {
            EXPECT_EQ(sample.frame_a, usize());
            EXPECT_EQ(sample.frame_b, usize(1));
            EXPECT_DOUBLE_EQ(sample.t, 0.0);
            EXPECT_DOUBLE_EQ(current, 0.0);
        } else if (mode == owe::Puppet::PlayMode::Mirror) {
            EXPECT_EQ(sample.frame_a, usize(1));
            EXPECT_EQ(sample.frame_b, usize());
            EXPECT_DOUBLE_EQ(sample.t, 0.0);
            EXPECT_DOUBLE_EQ(current, 1.0);
        } else {
            EXPECT_EQ(sample.frame_a, usize());
            EXPECT_EQ(sample.frame_b, usize(1));
            EXPECT_DOUBLE_EQ(sample.t, 1.0);
            EXPECT_DOUBLE_EQ(current, 1.0);
        }
    }
}

TEST(Puppet, ReplacementLayersBlendSequentiallyFromReference) {
    auto puppet = MakeReplacementPuppet();
    for (bool reverse : { false, true }) {
        owe::PuppetLayer                 layer(puppet.clone(), nullptr);
        owe::PuppetLayer::AnimationLayer authored[] = {
            { .id = reverse ? 2 : 1, .blend = reverse ? 0.25 : 0.5 },
            { .id = reverse ? 1 : 2, .blend = reverse ? 0.5 : 0.25 },
        };
        layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(authored, usize(2)));
        for (const auto& playback : layer.AnimationPlaybacks()) {
            playback->SetFrame(i32(1));
            playback->Pause();
        }
        EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(), reverse ? 16.5f : 19.0f);
        EXPECT_FLOAT_EQ(layer.boneTransform(1, 100.0)->translation().x(), reverse ? 16.5f : 19.0f);
    }
}

TEST(Puppet, FirstLayerWeightAndVisibilityDoNotSelectAnAbsoluteAnchor) {
    auto puppet = MakeReplacementPuppet();
    for (bool additive : { false, true }) {
        for (bool visible : { false, true }) {
            for (double weight : { 0.0, 0.5, 1.0 }) {
                owe::PuppetLayer                 layer(puppet.clone(), nullptr);
                owe::PuppetLayer::AnimationLayer authored {
                    .id       = 1,
                    .blend    = weight,
                    .visible  = visible,
                    .additive = additive,
                };
                layer.prepared(
                    slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
                EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(),
                                visible ? 4.0f + 6.0f * static_cast<float>(weight) : 4.0f);
            }
        }
    }
}

TEST(Puppet, TransformFlagsPreserveMaskedTracksAndAcceptZeroPoses) {
    for (int flag : { 0, 1, 2, 3 }) {
        auto  puppet = MakeReplacementPuppet();
        auto& track  = puppet->anims[usize()].bone_tracks[usize()];
        track.unk    = flag;
        for (auto& frame : track.frames) frame.position.setZero();
        puppet->prepared();
        owe::PuppetLayer                 layer(puppet.clone(), nullptr);
        owe::PuppetLayer::AnimationLayer authored { .id = 1 };
        layer.prepared(
            slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
        EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(), (flag & 1) ? 4.0f : 0.0f);
    }
    auto puppet = MakeReplacementPuppet();
    puppet->anims[usize()].bone_tracks[usize()].frames.clear();
    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored { .id = 1 };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
    EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(), 4.0f);
}

TEST(Puppet, MixedLayersAndMaskedReplacementPreserveCurrentPose) {
    for (bool reverse : { false, true }) {
        auto                             puppet = MakeReplacementPuppet();
        owe::PuppetLayer                 layer(puppet.clone(), nullptr);
        owe::PuppetLayer::AnimationLayer authored[] = {
            { .id = reverse ? 2 : 1, .blend = reverse ? 0.5 : 1.0, .additive = reverse },
            { .id = reverse ? 1 : 2, .blend = reverse ? 1.0 : 0.5, .additive = ! reverse },
        };
        layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(authored, usize(2)));
        EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(), reverse ? 10.0f : 23.0f);
    }
    auto puppet                                      = MakeReplacementPuppet();
    puppet->anims[usize(1)].bone_tracks[usize()].unk = 1;
    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored[] = { { .id = 1 }, { .id = 2 } };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(authored, usize(2)));
    EXPECT_FLOAT_EQ(layer.boneTransform(1, 0.0)->translation().x(), 10.0f);
}

TEST(Puppet, PartialReplacementInterpolatesRotationAndScaleFromReference) {
    auto  puppet    = MakeReplacementPuppet();
    auto& reference = *puppet->bones[usize()].animation_reference;
    reference.rotate(Eigen::AngleAxisf(0.4f, Eigen::Vector3f::UnitZ()));
    reference.scale(Eigen::Vector3f(2.0f, 3.0f, 1.0f));
    auto& track                      = puppet->anims[usize()].bone_tracks[usize()];
    track.frames[usize()].angle.x()  = -1.6f;
    track.frames[usize(1)].angle.x() = 1.2f;
    for (auto& frame : track.frames) frame.scale = Eigen::Vector3f(4.0f, 1.0f, 2.0f);
    puppet->prepared();
    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored { .id = 1, .blend = 0.25 };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
    Vec<owe::SceneAnimationEvent> events;
    auto                          playback = layer.AnimationPlaybacks()[usize()].clone();
    playback->Advance(0.0, events);
    playback->Advance(0.25, events);
    playback->Pause();
    Eigen::Quaterniond sample;
    sample.coeffs() = (0.75 * track.frames[usize()].quaternion.coeffs() +
                       0.25 * track.frames[usize(1)].quaternion.coeffs())
                          .normalized();
    const Eigen::Quaterniond reference_rotation(Eigen::AngleAxisd(0.4, Eigen::Vector3d::UnitZ()));
    Eigen::Quaterniond       expected_rotation;
    expected_rotation.coeffs() =
        (0.75 * reference_rotation.coeffs() + 0.25 * sample.coeffs()).normalized();
    Eigen::Affine3f expected = Eigen::Affine3f::Identity();
    expected.translate(Eigen::Vector3f(6.125f, 0.0f, 0.0f));
    expected.rotate(expected_rotation.cast<float>());
    expected.scale(Eigen::Vector3f(2.5f, 2.5f, 1.25f));
    EXPECT_TRUE(layer.boneTransform(1, 0.0)->matrix().isApprox(expected.matrix(), 0.0001f));
}

TEST(Puppet, SharedModelKeepsInstanceTransformsIndependent) {
    auto puppet = Arc<owe::Puppet>::make();
    puppet->bones.emplace_back();
    auto& child                    = puppet->bones.emplace_back();
    child.bind_parent              = 0;
    child.anim_parent              = 0;
    child.file_parent              = 0;
    child.local_bind.translation() = Eigen::Vector3f(0.0f, 5.0f, 0.0f);
    auto& animation                = puppet->anims.emplace_back();
    animation.id                   = 1;
    animation.fps                  = 1.0;
    animation.length               = 1;
    animation.mode                 = owe::Puppet::PlayMode::Single;
    auto& track                    = animation.bone_tracks.emplace_back();
    for (float x : { 10.0f, 20.0f }) {
        track.frames.push(owe::Puppet::BoneFrame {
            .position = Eigen::Vector3f(x, 0.0f, 0.0f),
            .angle    = Eigen::Vector3f::Zero(),
            .scale    = Eigen::Vector3f::Ones(),
        });
    }
    puppet->prepared();
    owe::PuppetLayer                 first(puppet.clone(), nullptr);
    owe::PuppetLayer                 second(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored { .id = 1 };
    auto layers = slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1));
    first.prepared(layers);
    second.prepared(layers);
    first.AnimationPlaybacks()[usize()]->Pause();
    second.AnimationPlaybacks()[usize()]->Pause();
    second.AnimationPlaybacks()[usize()]->SetFrame(i32(1));
    const auto first_frame = first.genFrame(0.0);
    ASSERT_EQ(first_frame.len(), usize(2));
    EXPECT_FLOAT_EQ(first_frame[usize()].translation().x(), 10.0f);
    EXPECT_FLOAT_EQ(first_frame[usize(1)].translation().x(), 10.0f);
    const auto second_frame = second.genFrame(0.0);
    EXPECT_FLOAT_EQ(second_frame[usize()].translation().x(), 20.0f);
    EXPECT_FLOAT_EQ(second_frame[usize(1)].translation().x(), 20.0f);
    EXPECT_FLOAT_EQ(first_frame[usize()].translation().x(), 10.0f);
    EXPECT_FLOAT_EQ(first_frame[usize(1)].translation().x(), 10.0f);

    first.AnimationPlaybacks()[usize()]->SetFrame(i32(1));
    EXPECT_FLOAT_EQ(first.boneTransform(2, 0.0)->translation().y(), 5.0f);
    first.AnimationPlaybacks()[usize()]->SetFrame(i32(0));
    EXPECT_FLOAT_EQ(first.genFrame(0.0)[usize(1)].translation().x(), 10.0f);
    EXPECT_FLOAT_EQ(second_frame[usize(1)].translation().x(), 20.0f);
    first.prepared(slice<owe::PuppetLayer::AnimationLayer> {});
    EXPECT_TRUE(first.genFrame(0.0)[usize(1)].matrix().isApprox(Eigen::Matrix4f::Identity()));
    EXPECT_FLOAT_EQ(second_frame[usize(1)].translation().x(), 20.0f);
}

TEST(Puppet, AdditiveUsesSeparateAnimationReference) {
    auto  puppet                  = Arc<owe::Puppet>::make();
    auto& bone                    = puppet->bones.emplace_back();
    bone.local_bind.translation() = Eigen::Vector3f(100.0f, 200.0f, 0.0f);
    Eigen::Affine3f reference     = Eigen::Affine3f::Identity();
    reference.translate(Eigen::Vector3f(10.0f, 20.0f, 0.0f));
    reference.rotate(Eigen::AngleAxisf(0.25f, Eigen::Vector3f::UnitZ()));
    reference.scale(Eigen::Vector3f(2.0f, 3.0f, 1.0f));
    bone.animation_reference.insert(Eigen::Affine3f(reference));
    for (int id : { 1, 2 }) {
        auto& animation  = puppet->anims.emplace_back();
        animation.id     = id;
        animation.fps    = 1.0f;
        animation.length = 1;
        animation.mode   = owe::Puppet::PlayMode::Single;
        auto& track      = animation.bone_tracks.emplace_back();
        for (int frame : { 0, 1 }) {
            track.frames.push(owe::Puppet::BoneFrame {
                .position = Eigen::Vector3f(10.0f + (id == 2 ? 4.0f * frame : 0.0f), 20.0f, 0.0f),
                .angle    = Eigen::Vector3f(0.0f, 0.0f, 0.25f),
                .scale    = Eigen::Vector3f(2.0f, 3.0f, 1.0f),
            });
        }
    }
    puppet->prepared();
    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored[] = {
        { .id = 1, .blend = 1.0, .visible = true },
        { .id = 2, .blend = 0.5, .visible = true, .additive = true },
    };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(authored, usize(2)));
    for (const auto& playback : layer.AnimationPlaybacks()) playback->Pause();
    auto expected = reference * bone.inv_bind;
    EXPECT_TRUE(layer.genFrame(0.0)[usize()].matrix().isApprox(expected.matrix(), 0.0001f));
    layer.AnimationPlaybacks()[usize(1)]->SetFrame(i32(1));
    expected.pretranslate(Eigen::Vector3f(2.0f, 0.0f, 0.0f));
    EXPECT_TRUE(layer.genFrame(0.0)[usize()].matrix().isApprox(expected.matrix(), 0.0001f));
}

TEST(Puppet, LegacyAdditiveOnlyStackUsesEachClipsFirstFrame) {
    auto puppet                                           = Arc<owe::Puppet>::make();
    puppet->additive_uses_first_frame                     = true;
    puppet->bones.emplace_back().local_bind.translation() = Eigen::Vector3f(100.0f, 0.0f, 0.0f);
    for (int id : { 1, 2 }) {
        auto& animation  = puppet->anims.emplace_back();
        animation.id     = id;
        animation.fps    = 1.0f;
        animation.length = 1;
        animation.mode   = owe::Puppet::PlayMode::Single;
        auto& track      = animation.bone_tracks.emplace_back();
        for (int frame : { 0, 1 }) {
            track.frames.push(owe::Puppet::BoneFrame {
                .position = Eigen::Vector3f(10.0f * id + 4.0f * frame, 0.0f, 0.0f),
                .angle    = Eigen::Vector3f::Zero(),
                .scale    = Eigen::Vector3f::Ones(),
            });
        }
    }
    puppet->prepared();
    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored[] = {
        { .id = 1, .blend = 1.0, .visible = true, .additive = true },
        { .id = 2, .blend = 0.5, .visible = true, .additive = true },
    };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(authored, usize(2)));
    for (const auto& playback : layer.AnimationPlaybacks()) playback->Pause();
    EXPECT_FLOAT_EQ(layer.genFrame(0.0)[usize()].translation().x(), -90.0f);
    layer.AnimationPlaybacks()[usize(1)]->SetFrame(i32(1));
    EXPECT_FLOAT_EQ(layer.genFrame(0.0)[usize()].translation().x(), -88.0f);
}

TEST(Puppet, ReferenceAdditiveUsesLocalRotationDeltaAndNormalizedLinearBlend) {
    using Eigen::AngleAxisd;
    using Eigen::Quaterniond;
    using Eigen::Vector3d;
    const Quaterniond reference(AngleAxisd(0.7, Vector3d::UnitX()));
    const Quaterniond base(AngleAxisd(0.6, Vector3d::UnitZ()));
    const Quaterniond sample_a =
        AngleAxisd(1.8, Vector3d::UnitY()) * AngleAxisd(-0.4, Vector3d::UnitX());
    const Quaterniond sample_b =
        AngleAxisd(4.4, Vector3d::UnitZ()) * AngleAxisd(1.5, Vector3d::UnitY());
    ASSERT_LT(sample_a.dot(sample_b), 0.0);

    auto            puppet = Arc<owe::Puppet>::make();
    auto&           bone   = puppet->bones.emplace_back();
    Eigen::Affine3f rest   = Eigen::Affine3f::Identity();
    rest.rotate(reference.cast<float>());
    rest.scale(Eigen::Vector3f(2.0f, 3.0f, 1.0f));
    bone.animation_reference.insert(Eigen::Affine3f(rest));
    for (int id : { 1, 2 }) {
        auto& animation  = puppet->anims.emplace_back();
        animation.id     = id;
        animation.fps    = 1.0;
        animation.length = 1;
        animation.mode   = owe::Puppet::PlayMode::Single;
        auto& track      = animation.bone_tracks.emplace_back();
        for (int frame : { 0, 1 }) {
            const Eigen::Vector3f angle = id == 1      ? Eigen::Vector3f(0.0f, 0.0f, 0.6f)
                                          : frame == 0 ? Eigen::Vector3f(-0.4f, 1.8f, 0.0f)
                                                       : Eigen::Vector3f(0.0f, 1.5f, 4.4f);
            track.frames.push(owe::Puppet::BoneFrame {
                .position = Eigen::Vector3f(10.0f, 0.0f, 0.0f),
                .angle    = angle,
                .scale    = Eigen::Vector3f(2.0f, 3.0f, 1.0f),
            });
        }
    }
    puppet->prepared();
    for (double weight : { 0.0, 0.25, 0.5, 1.0 }) {
        for (double t : { 0.0, 0.25, 1.0 }) {
            owe::PuppetLayer                 layer(puppet.clone(), nullptr);
            owe::PuppetLayer::AnimationLayer authored[] = {
                { .id = 1 },
                { .id = 2, .blend = weight, .additive = true },
            };
            layer.prepared(
                slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(authored, usize(2)));
            Vec<owe::SceneAnimationEvent> events;
            for (const auto& playback : layer.AnimationPlaybacks()) {
                playback->Advance(0.0, events);
                playback->Advance(t, events);
                playback->Pause();
            }
            Quaterniond sample;
            sample.coeffs() = ((1.0 - t) * sample_a.coeffs() - t * sample_b.coeffs()).normalized();
            Quaterniond delta = reference.conjugate() * sample;
            if (delta.w() < 0.0) delta.coeffs() *= -1.0;
            Quaterniond weighted;
            weighted.coeffs() = weight * delta.coeffs();
            weighted.w() += 1.0 - weight;
            weighted.normalize();
            Eigen::Affine3f expected = Eigen::Affine3f::Identity();
            expected.translate(
                Eigen::Vector3f(10.0f + 10.0f * static_cast<float>(weight), 0.0f, 0.0f));
            expected.rotate((base * weighted).cast<float>());
            expected.scale(Eigen::Vector3f(2.0f, 3.0f, 1.0f));
            EXPECT_TRUE(
                layer.genFrame(0.0)[usize()].matrix().isApprox(expected.matrix(), 0.00001f));
            EXPECT_TRUE(
                layer.genFrame(100.0)[usize()].matrix().isApprox(expected.matrix(), 0.00001f));
        }
    }
}

TEST(Puppet, BoneScalarCurvesDoNotMaskTransformSamples) {
    for (bool additive : { false, true }) {
        for (double weight : { 0.0, 0.5, 1.0 }) {
            auto  puppet    = MakeReplacementPuppet();
            auto& animation = puppet->anims[usize()];
            auto& curve     = animation.blend_curves.emplace_back();
            curve.values.push(0.0f);
            curve.values.push(1.0f);
            for (auto& frame : animation.bone_tracks[usize()].frames) frame.scale.y() = 0.0f;
            puppet->prepared();
            owe::PuppetLayer                 layer(puppet.clone(), nullptr);
            owe::PuppetLayer::AnimationLayer authored { .id       = 1,
                                                        .blend    = weight,
                                                        .additive = additive };
            layer.prepared(
                slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
            auto playback = layer.AnimationPlaybacks()[usize()].clone();
            playback->Pause();
            for (int frame : { 0, 1 }) {
                playback->SetFrame(i32(frame));
                const auto pose = layer.boneTransform(1, 0.0);
                ASSERT_TRUE(pose.is_some());
                EXPECT_NEAR(pose->linear()(1, 1), 1.0 - weight, 0.00001);
                EXPECT_NEAR(pose->translation().x(), 4.0 + weight * (6.0 + 10.0 * frame), 0.00001);
            }
        }
    }
}

TEST(Puppet, FirstFrameRotationDeltasUseReferenceLocalSpace) {
    auto puppet = Arc<owe::Puppet>::make();
    puppet->bones.emplace_back();
    puppet->additive_uses_first_frame = true;
    auto& animation                   = puppet->anims.emplace_back();
    animation.id                      = 1;
    animation.fps                     = 1.0;
    animation.length                  = 1;
    animation.mode                    = owe::Puppet::PlayMode::Single;
    auto& track                       = animation.bone_tracks.emplace_back();
    track.frames.push(owe::Puppet::BoneFrame {
        .position = Eigen::Vector3f::Zero(),
        .angle    = Eigen::Vector3f(0.6f, -0.4f, 0.2f),
        .scale    = Eigen::Vector3f::Ones(),
    });
    track.frames.push(owe::Puppet::BoneFrame {
        .position = Eigen::Vector3f::Zero(),
        .angle    = Eigen::Vector3f(-0.3f, 0.7f, -0.5f),
        .scale    = Eigen::Vector3f::Ones(),
    });
    puppet->prepared();
    const auto& base = track.frames[usize()].quaternion;
    const auto& end  = track.frames[usize(1)].quaternion;
    for (bool additive : { false, true }) {
        for (double weight : { 0.25, 0.5, 1.0 }) {
            owe::PuppetLayer::AnimationLayer authored {
                .id       = 1,
                .blend    = weight,
                .additive = additive,
            };
            for (float time : { 0.0f, 0.25f, 1.0f }) {
                owe::PuppetLayer layer(puppet.clone(), nullptr);
                layer.prepared(
                    slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
                Vec<owe::SceneAnimationEvent> events;
                const auto&                   playback = layer.AnimationPlaybacks()[usize()];
                playback->Advance(0.0, events);
                playback->Advance(time, events);
                playback->Pause();
                const auto expected = base.slerp(weight, base.slerp(time, end));
                EXPECT_TRUE(layer.genFrame(0.0)[usize()].linear().isApprox(
                    expected.toRotationMatrix().cast<float>(), 0.00001f));
            }
        }
    }
}

TEST(Puppet, SortCurvesDoNotScaleBoneTransforms) {
    for (float scalar : { 0.0f, -6100.0f, 9500.0f }) {
        auto puppet = Arc<owe::Puppet>::make();
        puppet->bones.emplace_back();
        auto& animation  = puppet->anims.emplace_back();
        animation.id     = 688;
        animation.mode   = owe::Puppet::PlayMode::Single;
        animation.fps    = 1.0f;
        animation.length = 1;
        auto& track      = animation.bone_tracks.emplace_back();
        track.frames.push(owe::Puppet::BoneFrame {
            .position = Eigen::Vector3f::Zero(),
            .angle    = Eigen::Vector3f::Zero(),
            .scale    = Eigen::Vector3f::Ones(),
        });
        track.frames.push(owe::Puppet::BoneFrame {
            .position = Eigen::Vector3f(4.0f, 0.0f, 0.0f),
            .angle    = Eigen::Vector3f::Zero(),
            .scale    = Eigen::Vector3f(1.0f, 0.5f, 1.0f),
        });
        auto& curve = animation.scalar_curves.emplace_back();
        curve.values.emplace_back(scalar);
        curve.values.emplace_back(scalar);
        puppet->prepared();
        owe::PuppetLayer                 layer(puppet.clone(), nullptr);
        owe::PuppetLayer::AnimationLayer authored {
            .id       = 688,
            .blend    = 0.5,
            .visible  = true,
            .additive = true,
        };
        layer.prepared(
            slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
        layer.AnimationPlaybacks()[usize()]->SetFrame(i32(1));
        layer.AnimationPlaybacks()[usize()]->Pause();
        auto matrices = layer.genFrame(0.0);
        ASSERT_EQ(matrices.len(), usize(1));
        EXPECT_FLOAT_EQ(matrices[usize()].translation().x(), 2.0f);
        EXPECT_FLOAT_EQ(matrices[usize()].linear()(1, 1), 0.75f);
    }
}

TEST(Puppet, DrawOrderUsesPlaybackAndStableIntegerKeys) {
    auto puppet = Arc<owe::Puppet>::make();
    for (int depth : { 100, 200, 300 }) puppet->bones.emplace_back().draw_order = depth;
    auto& animation  = puppet->anims.emplace_back();
    animation.id     = 42;
    animation.mode   = owe::Puppet::PlayMode::Single;
    animation.fps    = 1.0f;
    animation.length = 1;
    for (float target : { 500.0f, -200.0f, 100.0f }) {
        auto& curve = animation.scalar_curves.emplace_back();
        curve.values.push(0.0f);
        curve.values.emplace_back(target);
    }
    puppet->prepared();
    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored { .id = 42, .blend = 0.5, .visible = true };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(&authored, usize(1)));
    const owe::PuppetLayer::PartOrder parts[] = { { u32(0), i32(0) },
                                                  { u32(1), i32(0) },
                                                  { u32(2), i32(0) } };
    const auto input = slice<owe::PuppetLayer::PartOrder>::from_raw_parts(parts, usize(3));
    layer.AnimationPlaybacks()[usize()]->Pause();
    layer.AnimationPlaybacks()[usize()]->SetFrame(i32(1));
    auto order = layer.DrawOrder(input);
    ASSERT_EQ(order.len(), usize(3));
    EXPECT_EQ(order[usize(0)], usize(1));
    EXPECT_EQ(order[usize(1)], usize(2));
    EXPECT_EQ(order[usize(2)], usize(0));
    layer.AnimationPlaybacks()[usize()]->SetFrame(i32(0));
    order = layer.DrawOrder(input);
    EXPECT_EQ(order[usize(0)], usize(0));
    EXPECT_EQ(order[usize(1)], usize(1));
    EXPECT_EQ(order[usize(2)], usize(2));
}

TEST(Puppet, DrawOrderKeepsTiesAndAppliesPartOffsets) {
    auto puppet                             = Arc<owe::Puppet>::make();
    puppet->bones.emplace_back().draw_order = 100;
    puppet->prepared();
    owe::PuppetLayer layer(puppet.clone(), nullptr);
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer> {});
    const owe::PuppetLayer::PartOrder parts[] = { { u32(0), i32(0) },
                                                  { u32(0), i32(-200) },
                                                  { u32(0), i32(0) } };
    const auto                        order =
        layer.DrawOrder(slice<owe::PuppetLayer::PartOrder>::from_raw_parts(parts, usize(3)));
    EXPECT_EQ(order[usize(0)], usize(1));
    EXPECT_EQ(order[usize(1)], usize(0));
    EXPECT_EQ(order[usize(2)], usize(2));
}

TEST(Puppet, DrawOrderBoundsAdditiveAgainstCurrentAndSample) {
    auto puppet                             = Arc<owe::Puppet>::make();
    puppet->bones.emplace_back().draw_order = 100;
    puppet->bones.emplace_back().draw_order = 100;
    for (int id : { 1, 2 }) {
        auto& animation  = puppet->anims.emplace_back();
        animation.id     = id;
        animation.fps    = 1.0f;
        animation.length = 1;
        animation.scalar_curves.emplace_back().values.push(id == 1 ? 300.0f : 150.0f);
        animation.scalar_curves.emplace_back().values.push(id == 1 ? 200.0f : 325.0f);
    }
    puppet->prepared();
    owe::PuppetLayer                 layer(puppet.clone(), nullptr);
    owe::PuppetLayer::AnimationLayer authored[] = {
        { .id = 1, .blend = 1.0, .visible = true },
        { .id = 2, .blend = 1.0, .visible = true, .additive = true },
    };
    layer.prepared(slice<owe::PuppetLayer::AnimationLayer>::from_raw_parts(authored, usize(2)));
    const owe::PuppetLayer::PartOrder parts[] = { { u32(0), i32(0) }, { u32(1), i32(0) } };
    const auto                        order =
        layer.DrawOrder(slice<owe::PuppetLayer::PartOrder>::from_raw_parts(parts, usize(2)));
    EXPECT_EQ(order[usize(0)], usize(0));
    EXPECT_EQ(order[usize(1)], usize(1));
}

TEST(MdlMesh, DrawOrderWithoutAnimationPreservesFileOrder) {
    auto puppet = Arc<owe::Puppet>::make();
    puppet->prepared();
    auto layer = Arc<owe::PuppetLayer>::make(puppet.clone(), nullptr);
    layer->prepared(slice<owe::PuppetLayer::AnimationLayer> {});
    owe::Mdl::Mesh source;
    source.parts.push(owe::Mdl::Mesh::Part { 2, 0, 3 });
    owe::SceneMesh::Submesh submesh;
    submesh.draw_ranges.push_back({ u32(0), u32(3) });
    owe::MdlParser::BindDrawOrder(submesh, source, layer.clone());
    EXPECT_TRUE(submesh.draw_range_order.is_none());
}

TEST(MdlMesh, DrawOrderOwnsFilteredPartMapping) {
    auto puppet = Arc<owe::Puppet>::make();
    for (int depth : { 100, 200, 300 }) puppet->bones.emplace_back().draw_order = depth;
    puppet->anims.emplace_back().scalar_curves.emplace_back();
    puppet->prepared();
    auto layer = Arc<owe::PuppetLayer>::make(puppet.clone(), nullptr);
    layer->prepared(slice<owe::PuppetLayer::AnimationLayer> {});
    owe::SceneMesh::Submesh submesh;
    {
        owe::Mdl::Mesh source;
        source.parts.push(owe::Mdl::Mesh::Part { 2, 0, 3 });
        source.parts.push(owe::Mdl::Mesh::Part { 1, 3, 3 });
        source.parts.push(owe::Mdl::Mesh::Part { 0, 6, 3 });
        submesh.draw_ranges.push_back({ u32(0), u32(3) });
        submesh.draw_ranges.push_back({ u32(6), u32(3) });
        owe::MdlParser::BindDrawOrder(submesh, source, layer.clone());
    }
    ASSERT_TRUE(submesh.draw_range_order.is_some());
    const auto order = (*submesh.draw_range_order)->operator()();
    ASSERT_EQ(order.len(), usize(2));
    EXPECT_EQ(order[usize(0)], usize(1));
    EXPECT_EQ(order[usize(1)], usize(0));
}

TEST(MdlMesh, Mdlv26GroupsAndMdla7ExtensionsRespectBlockBoundaries) {
    const auto dir = std::filesystem::temp_directory_path() / "owe-mdl-groups";
    std::filesystem::create_directories(dir);
    MdlMount mount(dir);
    ASSERT_TRUE(mount.ok());

    std::vector<std::uint8_t> bytes;
    auto append = [&](std::string_view text) {
        AppendString(bytes, text);
    };
    auto word = [&](std::uint32_t value) {
        AppendU32(bytes, value);
    };
    auto zeros = [&](std::size_t count) {
        bytes.insert(bytes.end(), count, 0);
    };
    auto offset = [&] {
        return static_cast<std::uint32_t>(bytes.size());
    };
    append("MDLV0026");
    word(1);
    word(1);
    word(1);
    append("mesh.json");
    zeros(4 + 24); // flags and bounds
    word(1);
    zeros(4 + 4 + 2 + 4); // empty vertices, indices, parts and masks
    word(0);
    word(1);
    zeros(2); // selected entry
    word(1);
    word(1);
    const auto index = bytes.size();
    word(0);
    append("MDLS0001");
    word(offset() + 8);
    word(0);
    append("MDLA0007");
    const auto end = bytes.size();
    word(0);
    word(2);
    auto animation = [&](unsigned id) {
        word(id);
        word(0);
        append("clip");
        append("loop");
        word(0x41c00000);           // 24 fps
        zeros(12 + 4 + 2 + 24 + 1); // no tracks, bounds, draw order
        word(0);                    // events
    };
    animation(1);
    word(1);
    word(2);
    word(0);
    const auto size = bytes.size();
    word(3);
    append("ab"); // three bytes with the terminating zero
    animation(2);
    word(0);
    zeros(12);
    for (unsigned i = 0; i < 4; ++i) bytes[end + i] = static_cast<std::uint8_t>(offset() >> (8 * i));
    bytes.push_back(0);
    auto parse = [&](owe::Mdl& mdl) {
        WriteBytes(dir / "test.mdl", bytes);
        owe::Services context;
        return mount.Parse("test.mdl", context, mdl);
    };
    owe::Mdl valid;
    ASSERT_TRUE(parse(valid));
    ASSERT_EQ(valid.mesh_groups.len(), usize(1));
    ASSERT_EQ(valid.mesh_groups[usize()].entries.len(), usize(1));
    ASSERT_EQ(valid.mesh_groups[usize()].entries[usize()].len(), usize(1));
    EXPECT_EQ(valid.mesh_groups[usize()].entries[usize()][usize()], 0u);
    ASSERT_TRUE(valid.puppet.is_some());
    ASSERT_EQ((*valid.puppet)->anims.len(), usize(2));
    EXPECT_EQ((*valid.puppet)->anims[usize(1)].id, 2);

    bytes[size] = std::uint8_t(255);
    owe::Mdl bad_extension;
    EXPECT_FALSE(parse(bad_extension));
    bytes[size]  = std::uint8_t(3);
    bytes[index] = std::uint8_t(1);
    owe::Mdl bad_index;
    EXPECT_FALSE(parse(bad_index));
    std::filesystem::remove_all(dir);
}

std::size_t FloatOffset(const owe::SceneVertexArray& vertices, ref<str> name) {
    return static_cast<std::size_t>(
               vertices.GetAttrOffsetMap().at(rstd::cppstd::to_string(name)).offset.to_primitive()) /
           sizeof(float);
}

TEST(MdlMesh, ExplicitUvScalePreservesSecondaryCoordinatesAndSource) {
    for (bool parts : { false, true }) {
        for (int secondary : { 0, 1, 2 }) {
            owe::Mdl::Mesh source;
            source.positions.push(array<float, 3> { 1.0f, 2.0f, 3.0f });
            source.texcoords.push(array<float, 2> { 0.5f, 0.75f });
            source.indices.push(array<rstd::uint32_t, 3> { 0u, 0u, 0u });
            if (parts) source.parts.push(owe::Mdl::Mesh::Part { 0, 0, 3 });
            if (secondary == 1) source.part_uv2.push(array<float, 2> { 0.125f, 0.25f });
            if (secondary == 2) source.texcoord2.push(array<float, 2> { 0.125f, 0.25f });

            for (const auto scale :
                 { array<float, 2> { 0.5f, 0.25f }, array<float, 2> { 1.0f, 1.0f } }) {
                owe::SceneMesh::Submesh submesh;
                owe::MdlParser::GenMeshFromMdl(submesh, source, scale);
                ASSERT_EQ(submesh.vertex_arrays.size(), 1u);
                const auto& vertex = submesh.vertex_arrays[0];
                const auto  uv     = FloatOffset(vertex, owe::VAttr::TexCoord.name);
                EXPECT_FLOAT_EQ(vertex.Data()[uv], 0.5f * scale[usize()]);
                EXPECT_FLOAT_EQ(vertex.Data()[uv + 1], 0.75f * scale[usize(1)]);
                EXPECT_FLOAT_EQ(vertex.Data()[0], 1.0f);
                EXPECT_FLOAT_EQ(vertex.Data()[1], 2.0f);
                EXPECT_FLOAT_EQ(vertex.Data()[2], 3.0f);
                if (secondary != 0) {
                    const auto uv4 =
                        FloatOffset(vertex, owe::VAttr::TexCoordVec4.name);
                    EXPECT_FLOAT_EQ(vertex.Data()[uv4], 0.5f * scale[usize()]);
                    EXPECT_FLOAT_EQ(vertex.Data()[uv4 + 1], 0.75f * scale[usize(1)]);
                    EXPECT_FLOAT_EQ(vertex.Data()[uv4 + 2], 0.125f);
                    EXPECT_FLOAT_EQ(vertex.Data()[uv4 + 3], 0.25f);
                }
                EXPECT_FLOAT_EQ(source.texcoords[usize()][usize()], 0.5f);
                EXPECT_FLOAT_EQ(source.texcoords[usize()][usize(1)], 0.75f);
            }
        }
    }
}

TEST(MdlMesh, MaskUvScaleMatchesMainMeshWithoutChangingPartSelection) {
    owe::Mdl::Mesh source;
    source.positions.push(array<float, 3> { 1.0f, 2.0f, 3.0f });
    source.texcoords.push(array<float, 2> { 0.5f, 0.75f });
    source.part_uv2.push(array<float, 2> { 0.125f, 0.25f });
    source.indices.push(array<rstd::uint32_t, 3> { 0u, 0u, 0u });
    source.indices.push(array<rstd::uint32_t, 3> { 0u, 0u, 0u });
    source.parts.push(owe::Mdl::Mesh::Part { 12, 0, 3 });
    source.parts.push(owe::Mdl::Mesh::Part { 34, 3, 3 });
    Vec<rstd::uint32_t> selected;
    selected.push(1u);
    for (const auto scale : { array<float, 2> { 0.5f, 0.25f }, array<float, 2> { 1.0f, 1.0f } }) {
        owe::SceneMesh::Submesh main, mask;
        owe::MdlParser::GenMeshFromMdl(main, source, scale);
        owe::MdlParser::GenMaskSubmeshFromMdl(mask, source, selected.as_slice(), scale);
        ASSERT_EQ(mask.draw_ranges.size(), 1u);
        EXPECT_EQ(mask.draw_ranges[0].first_index, u32(3));
        EXPECT_EQ(mask.draw_ranges[0].index_count, u32(3));
        const auto& vertex  = mask.vertex_arrays[0];
        const auto& primary = main.vertex_arrays[0];
        const auto  uv =
            FloatOffset(vertex, owe::VAttr::TexCoord.name);
        EXPECT_FLOAT_EQ(vertex.Data()[uv], 0.5f * scale[usize()]);
        EXPECT_FLOAT_EQ(vertex.Data()[uv + 1], 0.75f * scale[usize(1)]);
        EXPECT_FLOAT_EQ(vertex.Data()[uv], primary.Data()[uv]);
        EXPECT_FLOAT_EQ(vertex.Data()[uv + 1],
                        primary.Data()[uv + 1]);
    }
}

// 三个夹具各截断到每一个长度，每个字节各做两种位翻转（最高位把计数变成巨大值，低位让读法错位）：
// 解析器必须正常返回（成功或解析失败），不许 panic 或分配失败崩溃。
TEST(MdlParser, SurvivesTruncationAndBitFlips) {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("owe-mdl-mutants-" + std::to_string(rstd::process::id().to_primitive()));
    std::filesystem::create_directories(dir);
    const auto file = dir / "fixture.mdl";
    {
        MdlMount mount(dir);
        ASSERT_TRUE(mount.ok());
        const std::vector<std::uint8_t> fixtures[] = { MdlWithAllBlocks(),
                                                       MdlWithIkRig(),
                                                       MdlaV6WithFirstFlags(0x401) };
        for (const auto& original : fixtures) {
            std::size_t cases = 0, accepted = 0;
            auto        parse = [&](const std::vector<std::uint8_t>& bytes) {
                WriteBytes(file, bytes);
                owe::Services context;
                owe::Mdl      mdl;
                ++cases;
                accepted += mount.Parse("fixture.mdl", context, mdl);
            };
            for (std::size_t size = 0; size < original.size(); ++size)
                parse({ original.begin(), original.begin() + static_cast<std::ptrdiff_t>(size) });
            for (std::size_t i = 0; i < original.size(); ++i) {
                for (unsigned mask : { 0x80u, 1u << (i % 7) }) {
                    auto bytes = original;
                    bytes[i] ^= static_cast<std::uint8_t>(mask);
                    parse(bytes);
                }
            }
            EXPECT_EQ(cases, original.size() * 3);
            EXPECT_LT(accepted, cases);
        }
    }
    std::filesystem::remove(file);
    std::filesystem::remove(dir);
}

// 模糊测试与全语料对照的驱动，由 runs/fix-mdl-robust/fuzz_mdl.py 调用；不设变量时跳过。
// OWE_MDL_FUZZ_DIR 下的文件按 OWE_MDL_FUZZ_LIST（每行一个文件名）从第 OWE_MDL_FUZZ_START
// 行起逐个解析， 每个文件解析完追加一行 JSON 到 OWE_MDL_FUZZ_OUT
// 并刷新；进程若崩溃，脚本按已写行数定位崩溃的文件。
TEST(MdlParserFuzz, ParsesListedFiles) {
    const char* dir  = std::getenv("OWE_MDL_FUZZ_DIR");
    const char* list = std::getenv("OWE_MDL_FUZZ_LIST");
    const char* out  = std::getenv("OWE_MDL_FUZZ_OUT");
    if (dir == nullptr || list == nullptr || out == nullptr)
        GTEST_SKIP() << "OWE_MDL_FUZZ_DIR/LIST/OUT 未设置";
    const char*       start_text = std::getenv("OWE_MDL_FUZZ_START");
    const std::size_t start      = start_text ? std::strtoull(start_text, nullptr, 10) : 0;

    MdlMount mount(dir);
    ASSERT_TRUE(mount.ok());
    std::ifstream names(list);
    std::ofstream results(out, std::ios::app);
    std::string   name;
    for (std::size_t index = 0; std::getline(names, name); ++index) {
        if (index < start || name.empty()) continue;
        owe::Services context;
        bool          parsed = false;
        std::string   digest;
        const auto    begin = std::chrono::steady_clock::now();
        {
            // 结果在 Mdl 析构之后再写：析构也算在这个文件头上，卡在析构里时脚本不会记到下一个文件。
            owe::Mdl mdl;
            parsed = mount.Parse(name, context, mdl);
            if (parsed) digest = MdlDigest().Of(mdl);
        }
        const auto ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin)
                .count();
        results << "{\"index\":" << index << ",\"file\":\"" << JsonEscape(name)
                << "\",\"ok\":" << (parsed ? "true" : "false") << ",\"digest\":\"" << digest
                << "\",\"ms\":" << ms << ",\"diag\":\""
                << JsonEscape(context.diagnostics.empty() ? std::string_view()
                                                          : context.diagnostics.front())
                << "\"}" << std::endl;
    }
}
