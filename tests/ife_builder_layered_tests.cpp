/**
 * @file ife_builder_layered_tests.cpp
 * @brief The application tier of `Iris::File::Builder`: declare a tile table,
 *        append tiles (from many threads, in any order) and images, place the
 *        structure, finalize — and read back exactly what was put in.
 *
 * What this pins:
 *   - Round trip: every tile's bytes, the extent, one associated image (its
 *     orientation included), and the metadata come back through
 *     `abstract_file_structure` unchanged, and the file validates. The
 *     attributes declare METADATA_I2S at I2S 0.1, packed into VERSION as
 *     `major << 8 | minor` (0x0001, decided 2026-11-25), and read back as
 *     that major and minor.
 *   - Frames: every framed stream carries a frame at the offset its tile
 *     entry names (the ANCHOR — DESIGN_NOTES.md), naming the right global tile index;
 *     recovery finds every reference intact.
 *   - NULL_TILE is a legitimate "no tile here"; an unaccounted tile is refused.
 *   - A Z-stacked layer frames every stream even with frames switched off.
 *   - Every misuse throws, and a refused `tile_offsets` or `finalize` writes
 *     nothing.
 *   - The layout is the caller's: the same inputs placed in two orders give
 *     two valid files that read back alike, each block where it was put — a
 *     METADATA block `claim`ed early and `fill`ed last included.
 *   - File-backed: `finalize` leaves a complete, closed file the caller moves.
 *   - PNG is retired (spec `deprecated`, IFE 1.1): the Builder refuses a PNG
 *     associated image or annotation, naming the encoding, and writes
 *     nothing; a file a pre-retirement writer produced still validates and
 *     reads.
 *   - The clinical stream: `append_clinical` writes one CLINICAL_METADATA
 *     block, METADATA names it, and the stream reads back byte-exact with
 *     its encoding; a second stream, an undefined encoding, an empty stream,
 *     a METADATA naming another offset, and a stream after METADATA are each
 *     refused by name and write nothing.
 *   - TILE_TABLE is 46 bytes at 1.1 (decided 2026-11-29): MIP_LEVELS left the
 *     draft group, so TILE_LENGTH is its last field.
 *   - The summary (SB-1.3, D32): reserved right after the header before the
 *     first claim, and filled at `finalize` with each listed block's own
 *     offset and extent, the codec cipher's run included; `summary = false`
 *     writes none and claims from the header's end; a cipher placement that
 *     disagrees with the tile table is refused, naming both offsets.
 *
 * Self-contained (no framework). Non-zero exit on failure.
 */
#include "IFE_Builder.hpp"
#include "IrisFileExtension.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

using namespace Iris;
using namespace Iris::File;

namespace b = ::Iris::File::blocks;
namespace k = ::Iris::File::constants;

namespace {

int g_failures = 0;

#define IFE_CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        ++g_failures; \
    } \
} while (0)

/// Expect `fn` to throw exactly `E`.
template <class E>
bool throws(const std::function<void()>& fn) {
    try { fn(); } catch (const E&) { return true; } catch (...) { return false; }
    return false;
}

/// The abstraction of `at`; a failure to lift is a test failure, reported with
/// its message (the read path returns a Result, R-8).
Abstraction::File lifted(const FileAccessInfo& at) {
    Abstraction::File file;
    const Result result = abstract_file_structure(at, file);
    if (result.failed()) {
        std::fprintf(stderr, "FAIL: abstract_file_structure: %s\n", result.message.c_str());
        ++g_failures;
    }
    return file;
}

/// The Parser's cached lift, checked as `lifted` is. Valid while `parser` is.
const Abstraction::File& parsed(const Parser& parser) {
    static const Abstraction::File none;
    const Abstraction::File* file = &none;
    const Result result = parser.abstraction(file);
    if (result.failed()) {
        std::fprintf(stderr, "FAIL: Parser::abstraction: %s\n", result.message.c_str());
        ++g_failures;
    }
    return *file;
}

/// Expect `fn` to throw exactly `E`, with a message naming `name`.
template <class E>
bool throws_naming(const std::function<void()>& fn, std::string_view name) {
    try { fn(); }
    catch (const E& error) { return std::string_view(error.what()).find(name) != std::string_view::npos; }
    catch (...) { return false; }
    return false;
}

/// Two layers: layer 0 one tile, layer 1 a 2x2 grid — five global indices.
BuilderTileTableInfo two_layers(std::vector<uint16_t> planes = {}) {
    BuilderTileTableInfo info;
    info.encoding     = TILE_ENCODING_JPEG;
    info.format       = FORMAT_R8G8B8A8;
    info.extent.width  = 512;
    info.extent.height = 512;
    info.extent.layers = {LayerExtent{.xTiles = 1, .yTiles = 1, .scale = 0.5f},
                          LayerExtent{.xTiles = 2, .yTiles = 2, .scale = 1.0f}};
    info.planes = std::move(planes);
    return info;
}

/// Global index → (layer, tile) for two_layers().
struct Coord { uint32_t layer, tile; };
constexpr Coord COORDS[5] = {{0, 0}, {1, 0}, {1, 1}, {1, 2}, {1, 3}};

/// A distinct stream per global index: its own length and its own bytes.
std::vector<BYTE> stream_for(uint32_t global) {
    std::vector<BYTE> s(20 + 7 * global);
    for (size_t j = 0; j < s.size(); ++j) s[j] = static_cast<BYTE>(global * 37 + j);
    return s;
}

/// The I2S version the attributes conform to, and its ATTRIBUTES.VERSION
/// packing, `major << 8 | minor` (spec/ife_fields.json, decided 2026-11-25).
constexpr uint16_t I2S_MAJOR = 0;
constexpr uint16_t I2S_MINOR = 1;
constexpr uint16_t I2S_VERSION = static_cast<uint16_t>((I2S_MAJOR << 8) | I2S_MINOR);

Metadata some_metadata() {
    Metadata metadata;
    metadata.codec = {2025, 3, 2};
    metadata.attributes.type    = METADATA_I2S;
    metadata.attributes.version = I2S_VERSION;
    metadata.attributes["b.key"] = u8"two";
    metadata.attributes["a.key"] = u8"one";
    metadata.ICC_profile.assign(100, '\0');
    for (size_t i = 0; i < 100; ++i) metadata.ICC_profile[i] = static_cast<char>(i * 3);
    metadata.micronsPerPixel = 0.25f;
    metadata.magnification   = 40.f;
    return metadata;
}
constexpr uint32_t REVISION = 7;

/// Where write_structure put each block.
struct Placed { Offset table, metadata, icc, images, attributes; };

/// Compose the tile table from the Builder's placements: the tile offsets,
/// the layer extents, then the TILE_TABLE block naming both. Returns the
/// TILE_TABLE's offset.
Offset write_tile_table(const Builder& builder, const BuilderTileTableInfo& grid) {
    const auto tiles  = builder.tile_offsets();
    // The grid is the caller's; normalise the plane counts as set_tile_table does.
    const auto planes = grid.planes.empty()
        ? std::vector<uint16_t>(grid.extent.layers.size(), 0) : grid.planes;
    std::vector<b::LayerExtentEntry> extents;
    extents.reserve(grid.extent.layers.size());
    for (std::size_t l = 0; l < grid.extent.layers.size(); ++l)
        extents.push_back({.X_TILES  = grid.extent.layers[l].xTiles,
                           .Y_TILES  = grid.extent.layers[l].yTiles,
                           .SCALE    = grid.extent.layers[l].scale,
                           .Z_PLANES = planes[l]});
    const Offset tiles_at   = builder->append(b::TileOffsetsCreateInfo{.entries = tiles});
    const Offset extents_at = builder->append(b::LayerExtentsCreateInfo{.entries = extents});
    return builder->append(b::TileTableCreateInfo{
        .ENCODING             = static_cast<k::TileEncodings>(grid.encoding),
        .FORMAT               = static_cast<k::PixelFormats>(grid.format),
        .TILE_OFFSETS_OFFSET  = tiles_at,
        .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT             = grid.extent.width,
        .Y_EXTENT             = grid.extent.height,
        .TILE_LENGTH          = grid.tileLength});
}

/// Place everything after the tiles and seal. `metadata_first` reserves the
/// METADATA block right after the tile table and fills it once its children
/// exist (Iris-Slide's order: fixed-size blocks ahead of the ones that change);
/// otherwise METADATA is appended last. Either is legal — the order of the
/// calls is the order on disk.
Placed write_structure(const Builder& builder, const BuilderTileTableInfo& grid,
                       const Metadata& m, bool metadata_first = true) {
    Placed at{};
    at.table = write_tile_table(builder, grid);
    if (metadata_first) at.metadata = builder->claim(b::METADATA::header_size);
    at.icc = builder->append(b::IccProfileCreateInfo{
        .bytes = reinterpret_cast<const BYTE*>(m.ICC_profile.data()),
        .count = m.ICC_profile.size()});
    const auto img_entries = builder.image_entries();
    at.images = img_entries.empty() ? ::Iris::File::constants::NULL_OFFSET
                                    : builder->append(b::ImagesCreateInfo{.entries = img_entries});
    if (m.attributes.empty()) at.attributes = ::Iris::File::constants::NULL_OFFSET;
    else {
        std::vector<b::AttributeSizeEntry> pairs;
        pairs.reserve(m.attributes.size());
        for (const auto& [key, value] : m.attributes)
            pairs.push_back({.key   = key,
                             .value = std::string(reinterpret_cast<const char*>(value.data()),
                                                  value.size())});
        const Offset sizes_at = builder->append(b::AttributeSizesCreateInfo{.entries = pairs});
        const Offset bytes_at = builder->append(b::AttributeBytesCreateInfo{.entries = pairs});
        at.attributes = builder->append(b::AttributesCreateInfo{
            .FORMAT       = static_cast<::Iris::File::constants::MetadataFormats>(m.attributes.type),
            .VERSION      = m.attributes.version,
            .SIZES_OFFSET = sizes_at,
            .BYTES_OFFSET = bytes_at});
    }
    const b::MetadataCreateInfo metadata{
        .CODEC_MAJOR       = static_cast<uint16_t>(m.codec.major),
        .CODEC_MINOR       = static_cast<uint16_t>(m.codec.minor),
        .CODEC_BUILD       = static_cast<uint16_t>(m.codec.build),
        .ATTRIBUTES_OFFSET = at.attributes,
        .IMAGES_OFFSET     = at.images,
        .ICC_COLOR_OFFSET  = at.icc,
        .MICRONS_PIXEL     = m.micronsPerPixel,
        .MAGNIFICATION     = m.magnification};
    if (metadata_first) builder->fill(at.metadata, metadata);
    else                at.metadata = builder->append(metadata);
    builder.finalize({.tileTable = at.table, .metadata = at.metadata, .revision = REVISION});
    return at;
}

AssociatedImageInfo label_image() {
    return AssociatedImageInfo{.imageLabel   = "label",
                               .width        = 64,
                               .height       = 32,
                               .encoding     = IMAGE_ENCODING_JPEG,
                               .sourceFormat = FORMAT_B8G8R8A8,
                               .orientation  = ORIENTATION_90};
}
std::vector<BYTE> image_bytes() {
    std::vector<BYTE> s(50);
    for (size_t j = 0; j < s.size(); ++j) s[j] = static_cast<BYTE>(0xA0 + j);
    return s;
}

/// Append all five tiles from `threads` workers in a shuffled order.
void append_all(const Builder& builder, unsigned threads, uint16_t layer1_planes = 0) {
    std::vector<uint32_t> order = {0, 1, 2, 3, 4};
    std::mt19937 rng(12345);
    std::shuffle(order.begin(), order.end(), rng);
    std::vector<std::thread> pool;
    for (unsigned w = 0; w < threads; ++w)
        pool.emplace_back([&, w] {
            for (size_t i = w; i < order.size(); i += threads) {
                const uint32_t g = order[i];
                const auto s = stream_for(g);
                builder.append_tile(COORDS[g].layer, COORDS[g].tile, s.data(), s.size(),
                                    COORDS[g].layer == 1 ? layer1_planes : 0);
            }
        });
    for (auto& t : pool) t.join();
}

/// Read the file back and check every tile's bytes against stream_for().
void check_tiles(const FileAccessInfo& at, const Abstraction::File& file) {
    IFE_CHECK(file.tileTable.layers.size() == 2);
    if (file.tileTable.layers.size() != 2) return;
    for (uint32_t g = 0; g < 5; ++g) {
        const auto& entry = file.tileTable.layers[COORDS[g].layer][COORDS[g].tile];
        const auto expected = stream_for(g);
        IFE_CHECK(entry.size == expected.size());
        IFE_CHECK(entry.offset + entry.size <= at.file_size);
        if (entry.size == expected.size() && entry.offset + entry.size <= at.file_size)
            IFE_CHECK(std::memcmp(at.file_ptr + entry.offset, expected.data(), expected.size()) == 0);
    }
}

}  // namespace

int main() {
    // ---- (a) round trip, four threads, shuffled order ---------------------- //
    {
        const Builder builder = Builder::create({.capacity = 1ULL << 20});
        builder.set_tile_table(two_layers());
        append_all(builder, 4);
        const auto img = image_bytes();
        builder.append_image(label_image(), img.data(), img.size());
        const auto meta = some_metadata();
        write_structure(builder, two_layers(), meta);

        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const Abstraction::File file = lifted(at);
        IFE_CHECK(file.header.fileSize == builder.head());
        IFE_CHECK(file.header.revision == REVISION);
        IFE_CHECK(file.tileTable.encoding == TILE_ENCODING_JPEG);
        IFE_CHECK(file.tileTable.format == FORMAT_R8G8B8A8);
        IFE_CHECK(file.tileTable.extent.width == 512 && file.tileTable.extent.height == 512);
        IFE_CHECK(file.tileTable.extent.layers.size() == 2);
        IFE_CHECK(file.tileTable.tileLength == 256);
        check_tiles(at, file);

        const auto image = file.images.find("label");
        IFE_CHECK(image != file.images.end());
        if (image != file.images.end()) {
            IFE_CHECK(image->second.info.width == 64);
            IFE_CHECK(image->second.info.height == 32);
            IFE_CHECK(image->second.info.encoding == IMAGE_ENCODING_JPEG);
            IFE_CHECK(image->second.info.sourceFormat == FORMAT_B8G8R8A8);
            IFE_CHECK(image->second.info.orientation == ORIENTATION_90);
            IFE_CHECK(image->second.byteSize == img.size());
            IFE_CHECK(std::memcmp(at.file_ptr + image->second.offset, img.data(), img.size()) == 0);
        }

        IFE_CHECK(file.metadata.codec.major == 2025 && file.metadata.codec.minor == 3 &&
                  file.metadata.codec.build == 2);
        IFE_CHECK(file.metadata.attributes.size() == 2);
        IFE_CHECK(file.metadata.attributes.type == METADATA_I2S);
        IFE_CHECK(file.metadata.attributes.version == I2S_VERSION);
        IFE_CHECK((file.metadata.attributes.version >> 8) == I2S_MAJOR);
        IFE_CHECK((file.metadata.attributes.version & 0xFF) == I2S_MINOR);
        IFE_CHECK(file.metadata.attributes.at("a.key") == u8"one");
        IFE_CHECK(file.metadata.attributes.at("b.key") == u8"two");
        IFE_CHECK(file.metadata.ICC_profile == meta.ICC_profile);
        IFE_CHECK(file.metadata.micronsPerPixel == 0.25f);
        IFE_CHECK(file.metadata.magnification == 40.f);

        // ---- (b) frames at the anchor ------------------------------------- //
        for (uint32_t g = 0; g < 5; ++g) {
            const auto& entry = file.tileTable.layers[COORDS[g].layer][COORDS[g].tile];
            const b::TILE_PIXEL_DATA frame{at.file_ptr, entry.offset, at.file_size,
                                           b::VERSION_WRITTEN};
            IFE_CHECK(static_cast<bool>(frame.validate()));
            IFE_CHECK(frame.tile_index().value_or(~0u) == g);
        }
    }

    // ---- (c) NULL_TILE: a legitimate "no tile here" ------------------------ //
    {
        const Builder builder = Builder::create({.capacity = 1ULL << 20});
        builder.set_tile_table(two_layers());
        for (uint32_t g = 0; g < 5; ++g) {
            if (g == 3) { builder.append_null_tile(COORDS[g].layer, COORDS[g].tile); continue; }
            const auto s = stream_for(g);
            builder.append_tile(COORDS[g].layer, COORDS[g].tile, s.data(), s.size());
        }
        // Once accounted for, a position cannot be appended again.
        const auto s = stream_for(3);
        IFE_CHECK(throws<std::logic_error>([&] {
            builder.append_tile(COORDS[3].layer, COORDS[3].tile, s.data(), s.size()); }));
        write_structure(builder, two_layers(), some_metadata());

        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const auto file = lifted(at);
        const auto& null_entry = file.tileTable.layers[COORDS[3].layer][COORDS[3].tile];
        IFE_CHECK(null_entry.offset == k::NULL_TILE);
        IFE_CHECK(null_entry.size == 0);
    }

    // ---- (d) a Z-stacked layer frames every stream ------------------------- //
    {
        const Builder builder = Builder::create({.capacity = 1ULL << 20, .tile_frames = false});
        builder.set_tile_table(two_layers({0, 3}));
        // A stream may carry fewer planes than its layer's maximum, never more.
        const auto s = stream_for(1);
        IFE_CHECK(throws<std::invalid_argument>([&] { builder.append_tile(1, 0, s.data(), s.size(), 4); }));
        const auto s0 = stream_for(0);
        IFE_CHECK(throws<std::invalid_argument>([&] { builder.append_tile(0, 0, s0.data(), s0.size(), 2); }));
        append_all(builder, 2, /*layer1_planes=*/3);
        write_structure(builder, two_layers({0, 3}), some_metadata());

        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const auto file = lifted(at);
        check_tiles(at, file);
        IFE_CHECK(file.tileTable.planes.size() == 2);
        if (file.tileTable.planes.size() == 2) {
            IFE_CHECK(file.tileTable.planes[0] == 1);   // single plane reads back as 1
            IFE_CHECK(file.tileTable.planes[1] == 3);
        }
        for (uint32_t g = 0; g < 5; ++g) {
            const auto& entry = file.tileTable.layers[COORDS[g].layer][COORDS[g].tile];
            const b::TILE_PIXEL_DATA frame{at.file_ptr, entry.offset, at.file_size,
                                           b::VERSION_WRITTEN};
            const bool framed = static_cast<bool>(frame.validate());
            IFE_CHECK(framed == (COORDS[g].layer == 1));   // frames off; layer 1 framed anyway
            if (framed) {
                IFE_CHECK(frame.tile_index().value_or(~0u) == g);
                IFE_CHECK(frame.z_planes().value_or(0) == 3);
            }
        }
    }

    // ---- (e) misuse throws; a refused write writes nothing ----------------- //
    {
        const Builder builder = Builder::create({.capacity = 1ULL << 20});
        const auto s = stream_for(0);
        IFE_CHECK(throws<std::logic_error>([&] { builder.append_tile(0, 0, s.data(), s.size()); }));
        IFE_CHECK(throws<std::logic_error>([&] { builder.tile_offsets(); }));
        builder.set_tile_table(two_layers());
        IFE_CHECK(throws<std::logic_error>([&] { builder.set_tile_table(two_layers()); }));
        IFE_CHECK(throws<std::out_of_range>([&] { builder.append_tile(2, 0, s.data(), s.size()); }));
        IFE_CHECK(throws<std::out_of_range>([&] { builder.append_tile(1, 4, s.data(), s.size()); }));
        IFE_CHECK(throws<std::invalid_argument>([&] { builder.append_tile(0, 0, s.data(), 0); }));
        IFE_CHECK(throws<std::invalid_argument>([&] { builder.append_tile(0, 0, s.data(), Size{1} << 24); }));

        builder.append_tile(0, 0, s.data(), s.size());
        IFE_CHECK(throws<std::logic_error>([&] { builder.append_tile(0, 0, s.data(), s.size()); }));

        const auto img = image_bytes();
        builder.append_image(label_image(), img.data(), img.size());
        IFE_CHECK(throws<std::invalid_argument>([&] { builder.append_image(label_image(), img.data(), img.size()); }));

        // Tiles are still unwritten: the placement report refuses.
        const Offset before = builder.head();
        IFE_CHECK(throws<std::logic_error>([&] { builder.tile_offsets(); }));
        IFE_CHECK(builder.head() == before);
        for (uint32_t g = 1; g < 5; ++g) {
            const auto t = stream_for(g);
            builder.append_tile(COORDS[g].layer, COORDS[g].tile, t.data(), t.size());
        }

        // A fill must land inside claimed space, never in the header region.
        const b::MetadataCreateInfo empty_metadata{};
        IFE_CHECK(throws<std::out_of_range>([&] { builder->fill(builder.head(), empty_metadata); }));
        IFE_CHECK(throws<std::out_of_range>([&] { builder->fill(0, empty_metadata); }));
        // A header naming no roots is refused before it is written.
        IFE_CHECK(throws<std::invalid_argument>([&] { builder.finalize({}); }));

        // The caller composes the tile table from the placements.
        const Offset table_at    = write_tile_table(builder, two_layers());
        const Offset metadata_at = builder->append(empty_metadata);
        builder.finalize({.tileTable = table_at, .metadata = metadata_at});
        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        IFE_CHECK(throws<std::logic_error>([&] {
            builder.finalize({.tileTable = table_at, .metadata = metadata_at}); }));
    }

    // ---- (h) the layout is the caller's ----------------------------------- //
    {
        // The same inputs in two orders: METADATA reserved right after the tile
        // table and filled last, or appended last. Each block lies where it was
        // put, and both files read back alike.
        Abstraction::File files[2];
        for (const bool metadata_first : {true, false}) {
            const Builder builder = Builder::create({.capacity = 1ULL << 20});
            builder.set_tile_table(two_layers());
            append_all(builder, 1);
            const auto img = image_bytes();
            builder.append_image(label_image(), img.data(), img.size());
            const Placed placed = write_structure(builder, two_layers(), some_metadata(), metadata_first);
            IFE_CHECK(placed.table < placed.icc && placed.icc < placed.images &&
                      placed.images < placed.attributes);
            IFE_CHECK(metadata_first ? (placed.table < placed.metadata && placed.metadata < placed.icc)
                                     : placed.attributes < placed.metadata);
            const FileAccessInfo at{builder->base(), builder.head()};
            IFE_CHECK(validate_file_structure(at).succeeded());
            files[metadata_first] = lifted(at);
            check_tiles(at, files[metadata_first]);
        }
        IFE_CHECK(files[0].metadata.ICC_profile == files[1].metadata.ICC_profile);
        IFE_CHECK(files[0].metadata.attributes == files[1].metadata.attributes);
        IFE_CHECK(files[0].metadata.micronsPerPixel == files[1].metadata.micronsPerPixel);
        IFE_CHECK(files[0].images.size() == 1 && files[1].images.size() == 1);
    }

    // ---- (f) frames off round-trips, with no frames written ---------------- //
    {
        const Builder builder = Builder::create({.capacity = 1ULL << 20, .tile_frames = false});
        builder.set_tile_table(two_layers());
        append_all(builder, 3);
        write_structure(builder, two_layers(), some_metadata());
        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const auto file = lifted(at);
        check_tiles(at, file);
        for (uint32_t g = 0; g < 5; ++g) {
            const auto& entry = file.tileTable.layers[COORDS[g].layer][COORDS[g].tile];
            const b::TILE_PIXEL_DATA frame{at.file_ptr, entry.offset, at.file_size,
                                           b::VERSION_WRITTEN};
            IFE_CHECK(!frame.validate());
        }
    }

    // ---- (g) file-backed: closed at finalize, moved by the caller ---------- //
    {
        namespace fs = std::filesystem;
        std::random_device entropy;
        const std::string tag = std::to_string(entropy()) + std::to_string(entropy());
        const fs::path written = fs::temp_directory_path() / ("ife_layered_" + tag + ".iris");
        const fs::path moved   = fs::temp_directory_path() / ("ife_layered_" + tag + "_moved.iris");
        {
            const Builder builder = Builder::create({.filepath = written});
            builder.set_tile_table(two_layers());
            append_all(builder, 4);
            write_structure(builder, two_layers(), some_metadata());
            std::error_code ec;
            IFE_CHECK(fs::file_size(written, ec) == builder.head());
            fs::rename(written, moved, ec);                 // while the handle lives
            IFE_CHECK(!ec);
        }
        Memory mapped;
        const Result opened = create_memory({.filepath = moved, .read_only = true}, mapped);
        IFE_CHECK(opened.succeeded());
        if (mapped) {
            const FileAccessInfo at{mapped.base(), static_cast<Size>(fs::file_size(moved))};
            IFE_CHECK(validate_file_structure(at).succeeded());
            check_tiles(at, lifted(at));
            mapped.close();
        }
        std::error_code ec;
        fs::remove(written, ec);
        fs::remove(moved, ec);
    }

    // ---- (i) PNG is retired: refused on write, still read ------------------ //
    {
        const Builder builder = Builder::create({.capacity = 1ULL << 20});
        builder.set_tile_table(two_layers());
        append_all(builder, 1);
        const auto img = image_bytes();

        // The application tier refuses a PNG associated image by name, before
        // any byte or the label is taken.
        AssociatedImageInfo png = label_image();
        png.encoding = IMAGE_ENCODING_PNG;
        Offset before = builder.head();
        IFE_CHECK(throws_naming<std::invalid_argument>(
            [&] { builder.append_image(png, img.data(), img.size()); }, "IMAGE_ENCODING_PNG"));
        IFE_CHECK(builder.head() == before);
        IFE_CHECK(builder.image_entries().empty());
        builder.append_image(label_image(), img.data(), img.size());   // the label is still free

        // The block tier refuses the entries that would put PNG on the wire,
        // before it claims their space.
        std::vector<b::ImageEntry> png_images = builder.image_entries();
        png_images[0].ENCODING = k::ImageEncodings::IMAGE_ENCODING_PNG;
        const b::ImagesCreateInfo legacy_images{.entries = png_images};
        before = builder.head();
        IFE_CHECK(throws_naming<std::invalid_argument>(
            [&] { builder->append(legacy_images); }, "IMAGE_ENCODING_PNG"));
        IFE_CHECK(builder.head() == before);

        const std::vector<BYTE> mask(32, 0x5A);   // contents are not IFE's business
        const Offset mask_at = builder->append(b::AnnotationBytesCreateInfo{
            .bytes = mask.data(), .count = mask.size()});
        const std::vector<b::AnnotationEntry> png_notes = {{
            .IDENTIFIER   = 1,
            .BYTES_OFFSET = mask_at,
            .FORMAT       = k::AnnotationTypes::ANNOTATION_PNG,
            .X_SIZE       = 16.f,
            .Y_SIZE       = 16.f,
            .PIXEL_WIDTH  = 4,
            .PIXEL_HEIGHT = 8,
            .PARENT_ID    = Abstraction::Annotation::NULL_ID}};
        const b::AnnotationsCreateInfo legacy_notes{.entries = png_notes};
        before = builder.head();
        IFE_CHECK(throws_naming<std::invalid_argument>(
            [&] { builder->append(legacy_notes); }, "ANNOTATION_PNG"));
        IFE_CHECK(builder.head() == before);
        const Offset claimed = builder->claim(b::size_of(legacy_notes));
        IFE_CHECK(throws_naming<std::invalid_argument>(
            [&] { builder->fill(claimed, legacy_notes); }, "ANNOTATION_PNG"));

        // A writer from before the retirement stored both with the generated
        // store(), which the Builder's refusal does not gate. The file it
        // made validates, and both read back with their encoding.
        const Offset notes_at = claimed;
        IFE_CHECK(static_cast<bool>(b::store(builder->base(), notes_at, legacy_notes)));
        const Offset images_at = builder->claim(b::size_of(legacy_images));
        IFE_CHECK(static_cast<bool>(b::store(builder->base(), images_at, legacy_images)));
        const Offset table_at    = write_tile_table(builder, two_layers());
        const Offset metadata_at = builder->append(b::MetadataCreateInfo{
            .IMAGES_OFFSET      = images_at,
            .ANNOTATIONS_OFFSET = notes_at});
        builder.finalize({.tileTable = table_at, .metadata = metadata_at});

        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const Parser parser(at);
        const Abstraction::File& file = parsed(parser);
        const auto image = file.images.find("label");
        IFE_CHECK(image != file.images.end() && image->second.info.encoding == IMAGE_ENCODING_PNG);
        std::span<const BYTE> stream;
        IFE_CHECK(parser.image("label", stream).succeeded());
        IFE_CHECK(stream.size() == img.size() &&
                  std::memcmp(stream.data(), img.data(), img.size()) == 0);
        const auto note = file.annotations.find(1);
        IFE_CHECK(note != file.annotations.end() && note->second.type == ANNOTATION_PNG);
        IFE_CHECK(note != file.annotations.end() && note->second.byteSize == mask.size());
    }

    // ---- (j) the clinical stream ------------------------------------------- //
    {
        // A FHIR Bundle as JSON text. Its contents are not IFE's business; the
        // stream is carried byte for byte with its declared encoding.
        const std::string fhir =
            R"({"resourceType":"Bundle","type":"collection","entry":[{"resource":)"
            R"({"resourceType":"Patient","id":"p1","name":[{"family":"Doe"}]}}]})";
        const auto* json = reinterpret_cast<const BYTE*>(fhir.data());

        const Builder builder = Builder::create({.capacity = 1ULL << 20});
        builder.set_tile_table(two_layers());
        append_all(builder, 1);
        const Offset table_at    = write_tile_table(builder, two_layers());
        // Iris-Slide's order: METADATA reserved early and filled once the
        // blocks it names exist.
        const Offset metadata_at = builder->claim(b::METADATA::header_size);

        Offset before = builder.head();
        IFE_CHECK(throws_naming<std::invalid_argument>([&] {
            builder.append_clinical(k::ClinicalEncodings::CLINICAL_UNDEFINED, json, fhir.size()); },
            "CLINICAL_UNDEFINED"));
        IFE_CHECK(throws_naming<std::invalid_argument>([&] {
            builder.append_clinical(static_cast<k::ClinicalEncodings>(9), json, fhir.size()); },
            "encoding 9"));
        IFE_CHECK(throws_naming<std::invalid_argument>([&] {
            builder.append_clinical(k::ClinicalEncodings::CLINICAL_FHIR_JSON, json, 0); },
            "empty"));
        IFE_CHECK(builder.head() == before);

        const Offset clinical_at =
            builder.append_clinical(k::ClinicalEncodings::CLINICAL_FHIR_JSON, json, fhir.size());
        before = builder.head();
        IFE_CHECK(throws_naming<std::logic_error>([&] {
            builder.append_clinical(k::ClinicalEncodings::CLINICAL_HL7_V2, json, fhir.size()); },
            "CLINICAL_HL7_V2 refused; the file's one clinical stream is at offset " +
                std::to_string(clinical_at)));
        IFE_CHECK(builder.head() == before);

        // A METADATA naming some other block as its clinical stream would
        // orphan the one written.
        IFE_CHECK(throws_naming<std::invalid_argument>([&] {
            builder->fill(metadata_at, b::MetadataCreateInfo{.CLINICAL_OFFSET = table_at}); },
            std::to_string(clinical_at)));
        // The header must name the METADATA that names the stream.
        const Offset unfilled = builder->claim(b::METADATA::header_size);
        IFE_CHECK(throws_naming<std::logic_error>([&] {
            builder.finalize({.tileTable = table_at, .metadata = unfilled}); },
            std::to_string(clinical_at)));
        // Left NULL_OFFSET, the Builder names the stream it wrote.
        builder->fill(metadata_at, b::MetadataCreateInfo{.MICRONS_PIXEL = 0.25f});
        IFE_CHECK(throws_naming<std::logic_error>([&] {
            builder.append_clinical(k::ClinicalEncodings::CLINICAL_HL7_V2, json, fhir.size()); },
            "METADATA"));
        builder.finalize({.tileTable = table_at, .metadata = metadata_at});

        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const Abstraction::File file = parsed(Parser(at));
        IFE_CHECK(file.clinicalEncoding ==
                  static_cast<uint8_t>(k::ClinicalEncodings::CLINICAL_FHIR_JSON));
        IFE_CHECK(file.clinicalOffset == clinical_at + b::CLINICAL_METADATA::header_size);
        IFE_CHECK(file.clinicalSize == fhir.size());
        IFE_CHECK(file.clinicalSize == fhir.size() && file.clinicalOffset <= at.file_size &&
                  at.file_size - file.clinicalOffset >= fhir.size() &&
                  std::memcmp(at.file_ptr + file.clinicalOffset, json, fhir.size()) == 0);
    }

    // ---- (k) TILE_TABLE ends at TILE_LENGTH --------------------------- //
    // Decided 2026-11-29 (BL-11; RTM Wire_04): MIP_LEVELS served only the GPU
    // block encodings and left the draft 1.1 group with them, so the 1.1 block
    // is the bytes 1.0 defines plus TILE_LENGTH's two. Both sizes are the
    // generator's, so a later version that appends to TILE_TABLE leaves this
    // check on 1.1 standing.
    IFE_CHECK(b::TILE_TABLE::header_size_v1_1 == b::TILE_TABLE::header_size_v1_0 + sizeof(uint16_t));

    // ---- (l) the summary, reserved after the header and filled at finalize -- //
    // SB-1.3 (RTM Write_05): a reader that fetches byte ranges opens a slide in
    // two requests, the header with the summary, then the blocks it lists.
    {
        const Builder builder = Builder::create({.capacity = 1ULL << 20});
        IFE_CHECK(builder.head() == b::FILE_HEADER::header_size + b::FILE_SUMMARY::header_size);
        builder.set_tile_table(two_layers());
        append_all(builder, 4);
        const Placed placed = write_structure(builder, two_layers(), some_metadata());

        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const b::FILE_HEADER header{at.file_ptr, 0, at.file_size, b::VERSION_WRITTEN};
        const b::FILE_SUMMARY summary = header.summary_offset();
        IFE_CHECK(summary.__offset == b::FILE_HEADER::header_size);   // right after the header
        IFE_CHECK(summary.in_bounds());
        if (summary.in_bounds()) {
            const b::TILE_TABLE table{at.file_ptr, placed.table, at.file_size, b::VERSION_WRITTEN};
            const b::METADATA metadata{at.file_ptr, placed.metadata, at.file_size, b::VERSION_WRITTEN};
            const b::ICC_PROFILE icc{at.file_ptr, placed.icc, at.file_size, b::VERSION_WRITTEN};
            IFE_CHECK(summary.tile_table_offset().__offset == placed.table);
            IFE_CHECK(summary.tile_table_size() == table.extent());
            IFE_CHECK(summary.layer_extents_offset().__offset == table.layer_extents_offset().__offset);
            IFE_CHECK(summary.layer_extents_size() == table.layer_extents_offset().extent());
            IFE_CHECK(summary.tile_offsets_offset().__offset == table.tile_offsets_offset().__offset);
            IFE_CHECK(summary.tile_offsets_size() == table.tile_offsets_offset().extent());
            IFE_CHECK(summary.metadata_offset().__offset == placed.metadata);
            IFE_CHECK(summary.metadata_size() == metadata.extent());
            IFE_CHECK(summary.icc_profile_offset().__offset == placed.icc);
            IFE_CHECK(summary.icc_profile_size() == icc.extent());
            IFE_CHECK(summary.cipher_run_offset().__offset == k::NULL_OFFSET);
            IFE_CHECK(summary.cipher_run_size() == 0U);
        }
        // Every tile stream lies past the summary: the reservation came first.
        const Abstraction::File file = lifted(at);
        for (const auto& layer : file.tileTable.layers)
            for (const auto& tile : layer)
                IFE_CHECK(tile.offset >= b::FILE_HEADER::header_size + b::FILE_SUMMARY::header_size);
    }
    {
        // No summary: today's layout, the first claim at the header's end.
        const Builder builder = Builder::create({.capacity = 1ULL << 20, .summary = false});
        IFE_CHECK(builder.head() == b::FILE_HEADER::header_size);
        builder.set_tile_table(two_layers());
        append_all(builder, 1);
        write_structure(builder, two_layers(), some_metadata());
        const FileAccessInfo at{builder->base(), builder.head()};
        IFE_CHECK(validate_file_structure(at).succeeded());
        const b::FILE_HEADER header{at.file_ptr, 0, at.file_size, b::VERSION_WRITTEN};
        IFE_CHECK(header.summary_offset().__offset == k::NULL_OFFSET);
    }
    {
        // On the caller's arena the header is the caller's, so nothing is
        // reserved: the first claim lands at the caller's head.
        constexpr Offset CALLERS_HEAD = 4096;
        ::Iris::Memory memory;
        IFE_CHECK(::Iris::create_memory({.capacity = 1U << 20}, memory).succeeded());
        const Builder builder = Builder::create({.memory = &memory, .head = CALLERS_HEAD});
        IFE_CHECK(builder.head() == CALLERS_HEAD);
    }
    {
        // The codec cipher's run: the summary names what append_cipher placed,
        // and a placement the tile table does not name is refused.
        const std::vector<BYTE> model(16, 0x5A);
        const std::vector<CipherEntryInfo> entries = {{.firstLayer = 0, .lastLayer = 1, .model = model}};
        const auto build = [&entries](bool name_the_cipher) {
            const Builder builder = Builder::create({.capacity = 1ULL << 20});
            builder.set_tile_table(two_layers());
            append_all(builder, 1);
            CipherRunPlacement placement{};
            IFE_CHECK(builder.append_cipher(entries, placement).succeeded());
            const auto grid = two_layers();
            const Offset tiles_at   = builder->append(b::TileOffsetsCreateInfo{.entries = builder.tile_offsets()});
            const Offset extents_at = builder->append(b::LayerExtentsCreateInfo{.entries = {
                {.X_TILES = 1, .Y_TILES = 1, .SCALE = 0.5f}, {.X_TILES = 2, .Y_TILES = 2, .SCALE = 1.0f}}});
            const Offset table_at = builder->append(b::TileTableCreateInfo{
                .ENCODING = k::TileEncodings::TILE_ENCODING_JPEG, .FORMAT = k::PixelFormats::FORMAT_R8G8B8A8,
                .CIPHER_OFFSET = placement.at, .TILE_OFFSETS_OFFSET = tiles_at, .LAYER_EXTENTS_OFFSET = extents_at,
                .X_EXTENT = grid.extent.width, .Y_EXTENT = grid.extent.height, .TILE_LENGTH = grid.tileLength});
            const Offset metadata_at = builder->append(b::MetadataCreateInfo{});
            const BuilderFinalizeInfo finish{.tileTable = table_at, .metadata = metadata_at,
                                             .cipher = name_the_cipher ? placement : CipherRunPlacement{}};
            return std::tuple{builder, placement, finish};
        };
        {
            const auto [builder, placement, finish] = build(true);
            builder.finalize(finish);
            const FileAccessInfo at{builder->base(), builder.head()};
            IFE_CHECK(validate_file_structure(at).succeeded());
            const b::FILE_SUMMARY summary =
                b::FILE_HEADER{at.file_ptr, 0, at.file_size, b::VERSION_WRITTEN}.summary_offset();
            IFE_CHECK(summary.cipher_run_offset().__offset == placement.at);
            IFE_CHECK(summary.cipher_run_size() == placement.runSize);
            IFE_CHECK(summary.icc_profile_offset().__offset == k::NULL_OFFSET);
            IFE_CHECK(summary.icc_profile_size() == 0U);
        }
        {
            const auto [builder, placement, finish] = build(false);
            IFE_CHECK(throws_naming<std::invalid_argument>([&builder, &finish] { builder.finalize(finish); },
                                                           std::to_string(placement.at)));
        }
    }
    {
        // RTM Write_05
        // Each block the summary lists must be the block named there: an
        // offset that holds another block is refused naming the block and the
        // offset, since the bytes there give no extent to record.
        enum class Misnamed : uint8_t { TILE_TABLE, METADATA, LAYER_EXTENTS, TILE_OFFSETS, ICC_PROFILE };
        const auto refused = [](Misnamed misnamed, std::string_view block) {
            const Builder builder = Builder::create({.capacity = 1ULL << 20});
            builder.set_tile_table(two_layers());
            append_all(builder, 1);
            const auto grid = two_layers();
            const Offset tiles_at    = builder->append(b::TileOffsetsCreateInfo{.entries = builder.tile_offsets()});
            const Offset extents_at  = builder->append(b::LayerExtentsCreateInfo{.entries = {
                {.X_TILES = 1, .Y_TILES = 1, .SCALE = 0.5f}, {.X_TILES = 2, .Y_TILES = 2, .SCALE = 1.0f}}});
            const Offset metadata_at = builder->append(b::MetadataCreateInfo{
                .ICC_COLOR_OFFSET = misnamed == Misnamed::ICC_PROFILE ? tiles_at : k::NULL_OFFSET});
            const Offset table_at    = builder->append(b::TileTableCreateInfo{
                .ENCODING = k::TileEncodings::TILE_ENCODING_JPEG, .FORMAT = k::PixelFormats::FORMAT_R8G8B8A8,
                .TILE_OFFSETS_OFFSET  = misnamed == Misnamed::TILE_OFFSETS ? metadata_at : tiles_at,
                .LAYER_EXTENTS_OFFSET = misnamed == Misnamed::LAYER_EXTENTS ? metadata_at : extents_at,
                .X_EXTENT = grid.extent.width, .Y_EXTENT = grid.extent.height, .TILE_LENGTH = grid.tileLength});
            const BuilderFinalizeInfo finish{
                .tileTable = misnamed == Misnamed::TILE_TABLE ? metadata_at : table_at,
                .metadata  = misnamed == Misnamed::METADATA ? tiles_at : metadata_at};
            // Each wrong offset holds an earlier block, so the bytes named lie within the file.
            const bool tiles_named = misnamed == Misnamed::METADATA || misnamed == Misnamed::ICC_PROFILE;
            const Offset wrong_at  = tiles_named ? tiles_at : metadata_at;
            return throws_naming<std::invalid_argument>([&builder, &finish] { builder.finalize(finish); },
                                                        "names " + std::string(block) + " at " + std::to_string(wrong_at));
        };
        IFE_CHECK(refused(Misnamed::TILE_TABLE, "TILE_TABLE"));
        IFE_CHECK(refused(Misnamed::METADATA, "METADATA"));
        IFE_CHECK(refused(Misnamed::LAYER_EXTENTS, "LAYER_EXTENTS"));
        IFE_CHECK(refused(Misnamed::TILE_OFFSETS, "TILE_OFFSETS"));
        IFE_CHECK(refused(Misnamed::ICC_PROFILE, "ICC_PROFILE"));
    }

    if (g_failures == 0) std::printf("ife_builder_layered_tests: PASS\n");
    return g_failures == 0 ? 0 : 1;
}
