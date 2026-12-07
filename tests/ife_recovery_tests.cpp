/**
 * @file ife_recovery_tests.cpp
 * @brief The recovery census (RB-3), tested as FastFHIR tests
 *        its own (FastFHIR's `tests/cpp/test_recovery.cpp`: check_clean_census,
 *        census_single_flip_sweep).
 *
 *   1. A clean file is one attached island: every block and stream hangs from
 *      the header, nothing is open, nothing is a hole, and the census's links
 *      are exactly what generate_file_map records. Each cipher stream is the
 *      child of the entry that names it, and holds the lanes the Parser reads.
 *   2. A newer writer's longer blocks leave gaps an older reader reads as
 *      VersionSkew, never as holes -- and the same bytes claiming this build's
 *      version read as holes, so it is the version that decides.
 *   3. Single flips, one at a time, over every bit of every fixture: every
 *      point the census opens is one the flip explains, and every decided link
 *      whose word or whose child's witnesses the flip hit is open.
 *
 * Self-contained; non-zero exit on failure.
 */
#include "IFE_Builder.hpp"
#include "IFE_Parser.hpp"
#include "IFE_Recovery.hpp"
#include "IFE_Primitives.hpp"

#include "ife_builder_fixture.hpp"
#include "ife_corpus_path.hpp"
#include "ife_v11_fixture.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define IFE_CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        ++g_failures; \
    } \
} while (0)

using namespace Iris;
using namespace Iris::File;
namespace b = ::Iris::File::blocks;
namespace k = ::Iris::File::constants;
namespace p = ::Iris::File::primitives;

std::string g_corpus_dir;

Recovery::Census census_of(const std::vector<BYTE>& f) {
    Recovery::Census census;
    IFE_CHECK(Recovery({f.data(), f.size()}).census(census).succeeded());
    return census;
}

/// The scan's gaps; a failed scan is counted and reads as none.
std::vector<Abstraction::Gap> gaps_of(const std::vector<BYTE>& f) {
    Abstraction::FileMap map;
    IFE_CHECK(Recovery({f.data(), f.size()}).scan(map).succeeded());
    return map.gaps;
}

/// Whether a slot names a headerless stream, whose extent only its entry
/// claims, instead of a block. The test's own mapping, written apart from the
/// library's stream_entry so that each checks the other. A switch with no
/// default, so a new kind of slot is a compiler diagnostic here.
bool names_stream(Recovery::SlotRepr repr) {
    switch (repr) {
        case Recovery::SlotRepr::TileEntry:
        case Recovery::SlotRepr::CipherStream: return true;
        case Recovery::SlotRepr::Absolute:
        case Recovery::SlotRepr::Nested:       return false;
    }
    return false;
}

const Recovery::Edge* edge_at(const Recovery::Census& c, Offset seat) {
    const auto it = std::lower_bound(c.edges.begin(), c.edges.end(), seat,
                                     [](const Recovery::Edge& e, Offset s) { return e.slot.seat < s; });
    return (it != c.edges.end() && it->slot.seat == seat) ? &*it : nullptr;
}

// ---- 1. a clean file is one attached island ------------------------------ //

void check_clean_census(const std::vector<BYTE>& f, const std::string& fixture) {
    const Recovery::Census c = census_of(f);
    const std::size_t streams = std::count_if(c.edges.begin(), c.edges.end(), [](const Recovery::Edge& e) {
        return names_stream(e.slot.repr);
    });

    IFE_CHECK(c.anchors > 0);
    IFE_CHECK(c.islands.size() == 1);
    if (!c.islands.empty()) {
        IFE_CHECK(c.islands[0].attached && c.islands[0].root == 0);
        // Every block and every stream hangs from the header, the header included.
        IFE_CHECK(c.islands[0].members.size() == c.anchors + streams + 1);
    }
    IFE_CHECK(c.points.empty());
    IFE_CHECK(c.holes.empty());

    // The clean baseline: generate_file_map walks the same slots, so every
    // block and stream it records is the child of a decided link, and no link
    // names anything it does not record.
    Abstraction::FileMap map;
    IFE_CHECK(generate_file_map({f.data(), f.size()}, map).succeeded());
    std::set<Offset> children;
    for (const Recovery::Edge& e : c.edges) children.insert(e.child);
    std::size_t unlinked = 0;
    for (const auto& [off, entry] : map) unlinked += off != 0 && !children.contains(off);
    IFE_CHECK(unlinked == 0);
    IFE_CHECK(children.size() == map.size() - 1);
    if (!c.points.empty() || !c.holes.empty() || c.islands.size() != 1 || unlinked)
        std::fprintf(stderr, "  %s: %zu islands, %zu points, %zu holes, %zu unlinked map entries\n",
                     fixture.c_str(), c.islands.size(), c.points.size(), c.holes.size(), unlinked);
    std::printf("    %s: %zu blocks, %zu streams, %zu decided links\n", fixture.c_str(), c.anchors,
                streams, c.edges.size());
}

/// R-10.20.7 (RTM Recovery_01): a slide whose two cipher entries, one a
/// layer, share one ONNX model block, as `append_cipher` writes entries passing
/// the same bytes and as the specification allows (D36). Built with the
/// Builder, unframed, one tile in layer 0 and two in layer 1.
std::vector<BYTE> shared_model_slide() {
    const Builder builder = Builder::create({.capacity = Size{1} << 20, .tile_frames = false});
    BuilderTileTableInfo table;
    table.encoding      = TILE_ENCODING_JPEG;
    table.format        = FORMAT_R8G8B8A8;
    table.extent.width  = 512;
    table.extent.height = 256;
    for (std::uint32_t l = 0; l < 2; ++l) {
        table.extent.layers.push_back(LayerExtent{.xTiles = l + 1, .yTiles = 1, .scale = static_cast<float>(l + 1)});
        table.planes.push_back(1);
    }
    builder.set_tile_table(table);
    const std::vector<BYTE> tile(24, 0xCD), model(32, 0xCD);
    builder.append_tile(0, 0, tile.data(), tile.size());
    builder.append_tile(1, 0, tile.data(), tile.size());
    builder.append_tile(1, 1, tile.data(), tile.size());
    const std::vector<CipherEntryInfo> entries = {{.firstLayer = 0, .lastLayer = 0, .model = model},
                                                  {.firstLayer = 1, .lastLayer = 1, .model = model}};
    CipherRunPlacement placed{};
    IFE_CHECK(builder.append_cipher(entries, placed).succeeded());
    const Offset cipher_at = placed.at;
    const auto   offsets   = builder.tile_offsets();
    const Offset tiles_at  = builder->append(b::TileOffsetsCreateInfo{.entries = offsets});
    const std::vector<b::LayerExtentEntry> extents = {{.X_TILES = 1, .Y_TILES = 1, .SCALE = 1.0f, .Z_PLANES = 1},
                                                      {.X_TILES = 2, .Y_TILES = 1, .SCALE = 2.0f, .Z_PLANES = 1}};
    const Offset extents_at = builder->append(b::LayerExtentsCreateInfo{.entries = extents});
    const Offset table_at   = builder->append(b::TileTableCreateInfo{
        .ENCODING = k::TileEncodings::TILE_ENCODING_JPEG, .FORMAT = k::PixelFormats::FORMAT_R8G8B8A8,
        .CIPHER_OFFSET = cipher_at, .TILE_OFFSETS_OFFSET = tiles_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = 512, .Y_EXTENT = 256, .TILE_LENGTH = 256});
    const Offset metadata_at = builder->append(b::MetadataCreateInfo{.MICRONS_PIXEL = 0.25f});
    // The placement names the cipher's run in the FILE_SUMMARY the Builder
    // reserves after the header (SB-1.3).
    builder.finalize({.tileTable = table_at, .metadata = metadata_at, .cipher = placed});
    return {builder->base(), builder->base() + builder.head()};
}

void test_census_clean_file_is_one_attached_island() {
    for (const char* name : {"v1_0_witness.test_slide", "v1_1_witness.test_slide"})
        check_clean_census(ife_load_fixture(g_corpus_dir, name), name);
    check_clean_census(ife_builder_fixture(true), "Builder, frames");
    check_clean_census(ife_builder_fixture(false), "Builder, no frames");
    const std::vector<BYTE> shared = shared_model_slide();
    IFE_CHECK(validate_file_structure({shared.data(), shared.size()}).succeeded());
    check_clean_census(shared, "Builder, two cipher entries sharing a model");
}

/// R-10.20.7 (RTM Recovery_01): the 1.1 witness lays a cipher stream for each tile its expectations give
/// lanes. The census links each to the CIPHER_STREAM_OFFSETS entry naming it,
/// generate_file_map records it at that entry's SIZE, and every lane the
/// Parser hands out for the tile lies inside it.
void test_census_links_each_cipher_stream() {
    const std::vector<BYTE> f = ife_load_fixture(g_corpus_dir, "v1_1_witness.test_slide");
    IFE_CHECK(!f.empty());
    if (f.empty()) return;
    const Recovery::Census c = census_of(f);
    Abstraction::FileMap map;
    IFE_CHECK(generate_file_map({f.data(), f.size()}, map).succeeded());
    const Parser parser(FileAccessInfo{f.data(), f.size()});
    // The witness's one entry serves layer 0, so an entry's index is its tile's.
    const auto expected = v11_fixture::expectations().cipher.lanes;

    std::size_t linked = 0;
    for (const Recovery::Edge& e : c.edges) {
        if (e.slot.repr != Recovery::SlotRepr::CipherStream) continue;
        ++linked;
        const auto entry = map.find(e.child);
        IFE_CHECK(entry != map.end() && entry->second.type == Abstraction::MAP_ENTRY_CIPHER_STREAM &&
                  entry->second.size == e.slot.claim);
        std::array<std::span<const BYTE>, 255> lanes{};
        std::uint8_t count = 0;
        IFE_CHECK(parser.cipher_lanes(0, e.slot.index, lanes, count).succeeded());
        IFE_CHECK(e.slot.index < expected.size() && count == expected[e.slot.index].size());
        for (std::uint8_t i = 0; i < count; ++i) {
            const auto at = static_cast<Offset>(lanes[i].data() - f.data());
            IFE_CHECK(at >= e.child && at - e.child + lanes[i].size() <= e.slot.claim);
        }
    }
    const auto laid = std::count_if(expected.begin(), expected.end(),
                                    [](const std::vector<std::vector<std::uint8_t>>& tile) { return !tile.empty(); });
    IFE_CHECK(laid > 0);
    IFE_CHECK(linked == static_cast<std::size_t>(laid));
    std::printf("    v1_1_witness.test_slide: %zu cipher streams linked\n", linked);
}

/// R-10.20.7 (RTM Recovery_01): a CIPHER_STREAM_OFFSETS whose COUNT damage
/// inflated leaves the cipher streams it names in place. Every cipher stream
/// the clean census links stays linked from the same entry, and the census
/// links or opens no stream slot at an index past the array's entries, where
/// the streams' own bytes would be taken for entries. COUNT one past the
/// array, the file's size, and its type's maximum.
void test_an_inflated_stream_offsets_count_leaves_its_streams_linked() {
    const std::vector<BYTE> f = ife_load_fixture(g_corpus_dir, "v1_1_witness.test_slide");
    IFE_CHECK(!f.empty());
    if (f.empty()) return;
    Abstraction::FileMap map;
    IFE_CHECK(generate_file_map({f.data(), f.size()}, map).succeeded());
    const auto array = std::find_if(map.begin(), map.end(), [](const Abstraction::FileMap::value_type& entry) {
        return entry.second.type == Abstraction::MAP_ENTRY_CIPHER_STREAM_OFFSETS;
    });
    IFE_CHECK(array != map.end());
    if (array == map.end()) return;
    const Offset        count_at = array->first + p::ArrayHeader::COUNT;
    const std::uint32_t entries  = load<std::uint32_t>(f.data() + count_at);
    std::vector<Recovery::Edge> clean;
    for (const Recovery::Edge& e : census_of(f).edges)
        if (e.slot.repr == Recovery::SlotRepr::CipherStream) clean.push_back(e);
    IFE_CHECK(!clean.empty());

    const std::array<std::uint32_t, 3> inflated = {entries + 1, static_cast<std::uint32_t>(f.size()),
                                                   std::numeric_limits<std::uint32_t>::max()};
    for (const std::uint32_t count : inflated) {
        std::vector<BYTE> damaged = f;
        store<std::uint32_t>(damaged.data() + count_at, count);
        const Recovery::Census c = census_of(damaged);
        std::size_t linked = 0;
        for (const Recovery::Edge& e : c.edges) {
            if (e.slot.repr != Recovery::SlotRepr::CipherStream) continue;
            ++linked;
            IFE_CHECK(e.slot.index < entries);
        }
        for (const Recovery::Point& pt : c.points)
            IFE_CHECK(pt.kind != Recovery::PointKind::Open || pt.slot.repr != Recovery::SlotRepr::CipherStream ||
                      pt.slot.index < entries);
        for (const Recovery::Edge& e : clean)
            IFE_CHECK(edge_at(c, e.slot.seat) != nullptr && edge_at(c, e.slot.seat)->child == e.child);
        IFE_CHECK(linked == clean.size());
        std::printf("    COUNT %u over %u entries: %zu of %zu cipher streams linked\n", count, entries, linked,
                    clean.size());
    }
}

// ---- 2. a newer writer's skew is not a hole ------------------------------ //

/// A slide as a newer writer lays it out: its FILE_HEADER and its METADATA are
/// each four bytes longer than this build knows. Built with the block tier,
/// claiming the extra bytes right after each, and stamped `major.minor`.
std::vector<BYTE> newer_slide(std::uint16_t major, std::uint16_t minor) {
    const Builder builder = Builder::create({.capacity = Size{1} << 20});
    (void)builder->claim(4);   // the header's appended field
    // The metadata first, so its run is bounded by the next block: a run at the
    // end of the file is slack, whatever trails it.
    const Offset meta_at = builder->append(b::MetadataCreateInfo{.MICRONS_PIXEL = 0.25f});
    (void)builder->claim(4);   // the metadata's appended field
    const Offset stream   = builder->claim(16);
    std::fill_n(builder->base() + stream, 16, BYTE{0xCD});
    const std::vector<b::TileOffsetEntry>  tiles   = {{.OFFSET = stream, .SIZE = 16}};
    const std::vector<b::LayerExtentEntry> extents = {{.X_TILES = 1, .Y_TILES = 1, .SCALE = 1.0f}};
    const Offset tiles_at   = builder->append(b::TileOffsetsCreateInfo{.entries = tiles});
    const Offset extents_at = builder->append(b::LayerExtentsCreateInfo{.entries = extents});
    const Offset table_at   = builder->append(b::TileTableCreateInfo{
        .ENCODING = k::TileEncodings::TILE_ENCODING_JPEG, .FORMAT = k::PixelFormats::FORMAT_R8G8B8A8,
        .TILE_OFFSETS_OFFSET = tiles_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = 256, .Y_EXTENT = 256});
    builder->seal(b::FileHeaderCreateInfo{.EXTENSION_MAJOR = major, .EXTENSION_MINOR = minor,
                                          .TILE_TABLE_OFFSET = table_at, .METADATA_OFFSET = meta_at});
    return {builder->base(), builder->base() + builder.head()};
}

void test_newer_writer_skew_is_not_a_hole() {
    using Abstraction::GapClass;
    const std::vector<BYTE> newer = newer_slide(200, 0);
    const auto gaps = gaps_of(newer);
    IFE_CHECK(gaps.size() == 2);
    for (const auto& g : gaps) IFE_CHECK(g.class_ == GapClass::VersionSkew);
    const Recovery::Census c = census_of(newer);
    IFE_CHECK(c.holes.empty());
    IFE_CHECK(c.points.empty());
    IFE_CHECK(c.islands.size() == 1);

    // The control: the same layout claiming this build's version. Nothing
    // explains the runs, so they are holes -- the version is what decides.
    const std::vector<BYTE> same = newer_slide(IFE_SCHEMA_VERSION_MAJOR, IFE_SCHEMA_VERSION_MINOR);
    const auto same_gaps = gaps_of(same);
    IFE_CHECK(same_gaps.size() == 2);
    for (const auto& g : same_gaps) IFE_CHECK(g.class_ == GapClass::Hole);
}

/// A slide whose writer is newer and frames its tiles with a frame four bytes
/// longer than this build's. A frame grows away from its stream (TILE_FRAME's
/// trailer layout), so the four bytes sit in front of each frame this build
/// reads, stamped `major.minor`.
std::vector<BYTE> newer_framed_slide(std::uint16_t major, std::uint16_t minor) {
    constexpr Size STREAM = 16;
    constexpr Size APPENDED = 4;   // the newer writer's frame field
    // No FILE_SUMMARY: this writer seals its own header, naming none, so a
    // reserved summary would be a run of unwritten bytes (SB-1.3).
    const Builder builder = Builder::create({.capacity = Size{1} << 20, .summary = false});
    const Offset meta_at = builder->append(b::MetadataCreateInfo{.MICRONS_PIXEL = 0.25f});
    std::vector<b::TileOffsetEntry> tiles;
    for (std::uint32_t i = 0; i < 2; ++i) {
        const Offset at     = builder->claim(APPENDED + b::TILE_PIXEL_DATA::header_size + STREAM);
        const Offset anchor = at + APPENDED + b::TILE_PIXEL_DATA::header_size;
        IFE_CHECK(static_cast<bool>(b::store(builder->base(), anchor, b::TilePixelDataCreateInfo{.TILE_INDEX = i})));
        std::fill_n(builder->base() + anchor, STREAM, BYTE{0xCD});
        tiles.push_back({.OFFSET = anchor, .SIZE = static_cast<std::uint32_t>(STREAM)});
    }
    const std::vector<b::LayerExtentEntry> extents = {{.X_TILES = 2, .Y_TILES = 1, .SCALE = 1.0f}};
    const Offset tiles_at   = builder->append(b::TileOffsetsCreateInfo{.entries = tiles});
    const Offset extents_at = builder->append(b::LayerExtentsCreateInfo{.entries = extents});
    const Offset table_at   = builder->append(b::TileTableCreateInfo{
        .ENCODING = k::TileEncodings::TILE_ENCODING_JPEG, .FORMAT = k::PixelFormats::FORMAT_R8G8B8A8,
        .TILE_OFFSETS_OFFSET = tiles_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = 512, .Y_EXTENT = 256});
    builder->seal(b::FileHeaderCreateInfo{.EXTENSION_MAJOR = major, .EXTENSION_MINOR = minor,
                                          .TILE_TABLE_OFFSET = table_at, .METADATA_OFFSET = meta_at});
    return {builder->base(), builder->base() + builder.head()};
}

// SB-1.7 (RTM Wire_15): a newer writer's longer frame leaves its run in front of
// the frame, and it is version skew there as it is behind a longer block.
void test_newer_writer_frame_skew_is_not_a_hole() {
    using Abstraction::GapClass;
    const auto gaps = gaps_of(newer_framed_slide(200, 0));
    IFE_CHECK(gaps.size() == 2);
    for (const auto& g : gaps) IFE_CHECK(g.class_ == GapClass::VersionSkew);

    // The control: the same bytes claiming this build's version are holes.
    const auto same = gaps_of(newer_framed_slide(IFE_SCHEMA_VERSION_MAJOR, IFE_SCHEMA_VERSION_MINOR));
    IFE_CHECK(same.size() == 2);
    for (const auto& g : same) IFE_CHECK(g.class_ == GapClass::Hole);
}

/// An unframed slide with a run exactly a tile frame wide in front of its
/// stream, stamped `major.minor`. The run follows TILE_OFFSETS, whose layout
/// 1.1 leaves as 1.0 wrote it, so the run is a frame wide at either version.
std::vector<BYTE> frame_wide_run_slide(std::uint16_t major, std::uint16_t minor) {
    constexpr Size STREAM = 16;
    const Builder builder = Builder::create({.capacity = Size{1} << 20});
    const Offset meta_at = builder->append(b::MetadataCreateInfo{.MICRONS_PIXEL = 0.25f});
    std::vector<b::TileOffsetEntry> tiles(1);
    const Offset tiles_at = builder->claim(b::size_of(b::TileOffsetsCreateInfo{.entries = tiles}));
    const Offset run      = builder->claim(b::TILE_PIXEL_DATA::header_size + STREAM);
    const Offset stream   = run + b::TILE_PIXEL_DATA::header_size;
    std::fill_n(builder->base() + stream, STREAM, BYTE{0xCD});
    tiles[0] = {.OFFSET = stream, .SIZE = static_cast<std::uint32_t>(STREAM)};
    IFE_CHECK(static_cast<bool>(b::store(builder->base(), tiles_at, b::TileOffsetsCreateInfo{.entries = tiles})));
    const std::vector<b::LayerExtentEntry> extents = {{.X_TILES = 1, .Y_TILES = 1, .SCALE = 1.0f}};
    const Offset extents_at = builder->append(b::LayerExtentsCreateInfo{.entries = extents});
    const Offset table_at   = builder->append(b::TileTableCreateInfo{
        .ENCODING = k::TileEncodings::TILE_ENCODING_JPEG, .FORMAT = k::PixelFormats::FORMAT_R8G8B8A8,
        .TILE_OFFSETS_OFFSET = tiles_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = 256, .Y_EXTENT = 256});
    builder->seal(b::FileHeaderCreateInfo{.EXTENSION_MAJOR = major, .EXTENSION_MINOR = minor,
                                          .TILE_TABLE_OFFSET = table_at, .METADATA_OFFSET = meta_at});
    return {builder->base(), builder->base() + builder.head()};
}

// SB-1.7 (RTM Wire_15): a file older than the tile frame has no frame to lose,
// so a run a frame wide in front of a stream says nothing about the stream.
void test_a_file_before_frames_loses_no_frame() {
    const auto tile_point = [](const Recovery::Census& c) {
        return std::any_of(c.points.begin(), c.points.end(), [](const Recovery::Point& pt) {
            return pt.kind == Recovery::PointKind::Open && pt.slot.repr == Recovery::SlotRepr::TileEntry;
        });
    };
    IFE_CHECK(!tile_point(census_of(frame_wide_run_slide(1, 0))));
    // The control: at 1.1 the same run is where a frame was lost.
    IFE_CHECK(tile_point(census_of(frame_wide_run_slide(1, 1))));
}

// ---- 3. single flips ------------------------------------------------------ //

/// The bytes of a slot's word. A tile entry's word is its OFFSET and its SIZE.
bool word_holds(const Recovery::Slot& s, std::size_t byte) {
    return byte >= s.seat && byte < s.seat + 8;
}

/// The bytes of a slot's word a flip in which must open it. A stream entry's
/// SIZE is excluded: it is the stream's only length witness, so a SIZE that
/// shrinks contradicts nothing -- as FastFHIR's census does not police a
/// string's LENGTH.
bool word_must_open(const Recovery::Slot& s, std::size_t byte) {
    const std::size_t width = names_stream(s.repr) ? 5 : 8;
    return byte >= s.seat && byte < s.seat + width;
}

void census_single_flip_sweep(std::vector<BYTE> f, const char* fixture) {
    const Recovery::Census c0 = census_of(f);
    const std::size_t n = f.size();
    if (c0.edges.empty()) {
        std::fprintf(stderr, "FAIL: %s: the clean census decides no links to sweep\n", fixture);
        ++g_failures;
        return;
    }
    const std::uint32_t version = versioned_root(f.data(), f.size()).__version;

    // Which decided link each byte witnesses, from the clean census: the link
    // whose child's witnesses hold the byte, and the link whose word holds it.
    // A block's witnesses are its VALIDATION and tag; a framed tile stream's,
    // its frame's VALIDATION and TILE_INDEX; an unframed tile stream and a
    // cipher stream have none.
    std::vector<Offset> child_header_of(n, k::NULL_OFFSET), word_of(n, k::NULL_OFFSET);
    for (const Recovery::Edge& e : c0.edges) {
        std::size_t from = e.child, to = e.child + p::BlockHeader::HEADER_SIZE;
        if (e.slot.repr == Recovery::SlotRepr::CipherStream) to = from;
        if (e.slot.repr == Recovery::SlotRepr::TileEntry) {
            const b::TILE_PIXEL_DATA frame{f.data(), e.child, f.size(), version};
            const bool framed = e.child >= b::TILE_PIXEL_DATA::header_size &&
                                frame.validation() == e.child + b::TILE_PIXEL_DATA::offset::VALIDATION;
            from = framed ? e.child + b::TILE_PIXEL_DATA::offset::TILE_INDEX : e.child;
            to   = e.child;
        }
        for (std::size_t j = from; j < to && j < n; ++j) child_header_of[j] = e.slot.seat;
        for (std::size_t j = e.slot.seat; j < e.slot.seat + 8 && j < n; ++j)
            if (word_must_open(e.slot, j)) word_of[j] = e.slot.seat;
    }
    // A nested value's seat is sliced by its ATTRIBUTE_SIZES, so a flip there
    // moves every nested slot of the byte array it slices.
    std::map<Offset, std::pair<Offset, Offset>> slicing;   // bytes block -> its sizes block's range
    for (const Recovery::Edge& e : c0.edges)
        if (e.slot.expect == k::RecoveryCodes::RECOVER_ATTRIBUTE_SIZES)
            for (const Recovery::Edge& y : c0.edges)
                if (y.slot.parent == e.slot.parent && y.slot.expect == k::RecoveryCodes::RECOVER_ATTRIBUTE_BYTES)
                    slicing[y.child] = {e.child, e.child + b::ATTRIBUTE_SIZES{f.data(), e.child, f.size(), version}.extent()};

    std::map<std::string, std::size_t> wrong;
    std::vector<std::string> examples;
    std::size_t opened = 0;
    const auto record = [&](const char* what, std::size_t byte, int bit, const std::string& detail) {
        ++wrong[what];
        if (examples.size() < 12)
            examples.push_back("byte " + std::to_string(byte) + " bit " + std::to_string(bit) + " " + detail);
    };
    const auto explained = [&](const Recovery::Census& c, const Recovery::Point& pt, std::size_t byte) {
        if (pt.kind == Recovery::PointKind::ArrayExtent)
            return byte >= pt.array + p::ArrayHeader::STRIDE && byte < pt.array + p::ArrayHeader::HEADER_SIZE;
        const Recovery::Edge* e = edge_at(c0, pt.slot.seat);
        if (word_holds(pt.slot, byte) || (e != nullptr && child_header_of[byte] == pt.slot.seat))
            return true;
        // A flip in a block's own witnesses opens every slot that names it, a
        // FILE_SUMMARY slot as much as the chain's (SB-1.1), and the clean
        // census decides only the chain's.
        if (const Offset damaged = child_header_of[byte];
            damaged != k::NULL_OFFSET && !names_stream(pt.slot.repr)) {
            const Recovery::Edge* owner = edge_at(c0, damaged);
            if (owner != nullptr && pt.slot.stored == owner->child)
                return true;
        }
        if (pt.slot.repr == Recovery::SlotRepr::Nested) {
            const auto s = slicing.find(pt.slot.parent);
            if (s != slicing.end() && byte >= s->second.first && byte < s->second.second)
                return true;
        }
        // A flipped word that lands exactly on another slot's child makes that
        // child claimed twice, and both slots open. A stream has an extent
        // only its entry claims, so for stream entries landing ON is
        // overlapping: a stream moved over its neighbour opens both.
        for (const Recovery::Point& q : c.points) {
            if (e == nullptr || q.kind != Recovery::PointKind::Open || q.slot.seat == pt.slot.seat ||
                !word_holds(q.slot, byte))
                continue;
            if (q.slot.stored == e->child)
                return true;
            if (names_stream(q.slot.repr) && names_stream(e->slot.repr) &&
                q.slot.stored < e->child + e->slot.claim && e->child < q.slot.stored + q.slot.claim)
                return true;
        }
        return false;
    };

    // The header's version decides how every block is read, so a flip there
    // reads the whole file under another layout. Deciding the version first is
    // the header's (RB-4), as FastFHIR restores its header before the census.
    const std::size_t version_from = b::FILE_HEADER::offset::EXTENSION_MAJOR;
    const std::size_t version_to   = b::FILE_HEADER::offset::FILE_REVISION;

    for (std::size_t byte = 0; byte < n; ++byte)
        for (int bit = 0; bit < 8; ++bit) {
            if (byte >= version_from && byte < version_to) continue;
            f[byte] ^= static_cast<BYTE>(1u << bit);
            const Recovery::Census c = census_of(f);
            f[byte] ^= static_cast<BYTE>(1u << bit);
            opened += c.points.size();

            for (const Recovery::Point& pt : c.points)
                if (!explained(c, pt, byte))
                    record("an unexplained point", byte, bit,
                           "opened seat " + std::to_string(pt.slot.seat) +
                               (pt.kind == Recovery::PointKind::ArrayExtent
                                    ? " (array " + std::to_string(pt.array) + ")" : ""));

            // Every decided link the flip damaged must be open. At an array's
            // entries the census may ask about the array instead.
            const auto asked = [&c](const Recovery::Edge& e) {
                for (const Recovery::Point& pt : c.points)
                    if ((pt.kind == Recovery::PointKind::Open && pt.slot.seat == e.slot.seat) ||
                        (pt.kind == Recovery::PointKind::ArrayExtent && pt.array == e.slot.parent))
                        return true;
                return false;
            };
            // The FILE_HEADER's own words are the header's to restore (RB-4).
            if (const Recovery::Edge* e = word_of[byte] != k::NULL_OFFSET ? edge_at(c0, word_of[byte]) : nullptr;
                e != nullptr && e->slot.parent != 0 && !asked(*e))
                record("a damaged slot left closed", byte, bit, "left seat " + std::to_string(e->slot.seat) + " closed");
            if (const Recovery::Edge* e = child_header_of[byte] != k::NULL_OFFSET ? edge_at(c0, child_header_of[byte]) : nullptr;
                e != nullptr && !asked(*e))
                record("a damaged child left closed", byte, bit, "left seat " + std::to_string(e->slot.seat) + " closed");
        }

    std::size_t total_wrong = 0;
    for (const auto& [what, count] : wrong) {
        std::printf("    %s: %zu x %s\n", fixture, count, what.c_str());
        total_wrong += count;
    }
    for (const std::string& e : examples) std::printf("      e.g. %s\n", e.c_str());
    std::printf("    %s: %zu single flips over %zu bytes, %zu points opened\n", fixture, n * 8, n, opened);
    IFE_CHECK(total_wrong == 0);
}

// RTM Recovery_01
// A block's fields have a size its type and the file's version set, with no
// count or length a flip could change, so a tile entry damaged to point inside
// them is the one thing wrong: the census opens that entry alone and keeps the
// stream the block abuts. The Builder writes a stream right after its FILE_SUMMARY
// (SB-1.3), so an unframed stream there has the summary as its one neighbour
// before it, and the moved stream's own frame as its neighbour after.
void test_a_tile_entry_moved_into_a_block_opens_that_entry_alone() {
    const std::vector<BYTE> clean = ife_builder_fixture(false);
    const Recovery::Census c0 = census_of(clean);
    const b::FILE_HEADER header{clean.data(), 0, clean.size(), b::VERSION_WRITTEN};
    const Offset summary = header.summary_offset().__offset;
    const Offset table   = header.tile_table_offset().__offset;
    IFE_CHECK(summary != k::NULL_OFFSET);
    // A seat past the block's signature and within its fields: the summary's and the tile table's fields
    // run far beyond the signature, so a few bytes in is inside both.
    constexpr Offset FIELD_BYTES_IN = 3;
    constexpr Offset INSIDE = p::BlockHeader::HEADER_SIZE + FIELD_BYTES_IN;
    for (const Offset block : {summary, table})
        for (const Recovery::Edge& e : c0.edges) {
            if (e.slot.repr != Recovery::SlotRepr::TileEntry) continue;
            std::vector<BYTE> f = clean;
            ::Iris::File::store_u40(f.data() + e.slot.seat + b::TILE_OFFSETS::TILE_OFFSET::offset::OFFSET,
                                    block + INSIDE);
            const Recovery::Census c = census_of(f);
            IFE_CHECK(c.points.size() == 1);
            if (c.points.size() != 1)
                std::fprintf(stderr, "    the entry at seat %llu moved into the block at %llu opened %zu points\n",
                             static_cast<unsigned long long>(e.slot.seat), static_cast<unsigned long long>(block),
                             c.points.size());
            if (!c.points.empty()) IFE_CHECK(c.points.front().slot.seat == e.slot.seat);
        }
}

void test_census_single_flips() {
    for (const char* name : {"v1_0_witness.test_slide", "v1_1_witness.test_slide"})
        census_single_flip_sweep(ife_load_fixture(g_corpus_dir, name), name);
    census_single_flip_sweep(ife_builder_fixture(true), "Builder, frames");
    census_single_flip_sweep(ife_builder_fixture(false), "Builder, no frames");
    census_single_flip_sweep(shared_model_slide(), "Builder, two cipher entries sharing a model");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <corpus-dir>\n", argv[0]);
        return 2;
    }
    g_corpus_dir = ife_corpus_dir(argv[1]);

    test_census_clean_file_is_one_attached_island();
    test_census_links_each_cipher_stream();
    test_an_inflated_stream_offsets_count_leaves_its_streams_linked();
    test_newer_writer_skew_is_not_a_hole();
    test_newer_writer_frame_skew_is_not_a_hole();
    test_a_file_before_frames_loses_no_frame();
    test_a_tile_entry_moved_into_a_block_opens_that_entry_alone();
    test_census_single_flips();

    if (g_failures) {
        std::fprintf(stderr, "ife_recovery_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("ife_recovery_tests: all checks passed\n");
    return 0;
}
