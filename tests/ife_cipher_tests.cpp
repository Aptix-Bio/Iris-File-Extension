/**
 * @file ife_cipher_tests.cpp
 * @brief The codec cipher (R-10.20): its levels of optionality, every rule
 *        `validate_file_structure` enforces on its entries, the Builder that
 *        appends one to a slide already written, and the Parser's lanes and
 *        entries.
 *
 * Each entry serves a range of layers and holds a slot for its ONNX model, its
 * codebook, its entropy tables and its cipher stream offsets. The rule tests
 * build the smallest slide that exercises one rule through the Builder's block
 * tier and read it back through the public read path. Payload bytes are stubs:
 * what a model or a codebook means is the codec's business (DESIGN_NOTES.md), and
 * these tests pin where each block lies, how long it is and how its structural
 * fields agree.
 *
 * Self-contained (no framework). Non-zero exit on failure.
 */
#include "IFE_Builder.hpp"
#include "IFE_Parser.hpp"
#include "IFE_Primitives.hpp"
#include "IrisFileExtension.hpp"

#include "ife_corpus_path.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <concepts>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace b = ::Iris::File::blocks;
namespace k = ::Iris::File::constants;
using ::Iris::BYTE;
using ::Iris::File::Builder;
using ::Iris::File::Offset;
using ::Iris::File::Size;
using Entries = std::vector<b::CipherEntry>;   ///< the codec cipher's entries, as the Builder takes them

namespace {

int g_failures = 0;

#define IFE_CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        ++g_failures; \
    } \
} while (0)

template <class Error, class Call>
    requires std::invocable<Call&>
bool throws(Call&& call) {
    try { call(); } catch (const Error&) { return true; } catch (...) { return false; }
    return false;
}

/// The bytes of a lane's initial state and of one refill word, from the coder's
/// parameters the specification names.
constexpr std::size_t STATE_BYTES  = k::RANS_STATE_BITS / 8;
constexpr std::size_t REFILL_BYTES = k::RANS_REFILL_BITS / 8;

/// One lane's run: its initial state (RANS_STATE_LOWER_BOUND) and `refills`
/// words. IFE frames it and never decodes it.
std::vector<BYTE> lane_run(std::size_t refills) {
    std::vector<BYTE> run(STATE_BYTES + REFILL_BYTES * refills, 0x5A);
    ::Iris::File::store<std::uint32_t>(run.data(), k::RANS_STATE_LOWER_BOUND);
    return run;
}

/// A VQ index stream as it lies in a file: LANES, LENGTHS[0], then one lane's
/// run of `run` bytes, so a test can make the run malformed.
std::vector<BYTE> one_lane(std::uint32_t run = STATE_BYTES + REFILL_BYTES) {
    std::vector<BYTE> s(1 + 4 + run, 0x5A);
    s[0] = 1;
    ::Iris::File::store<std::uint32_t>(s.data() + 1, run);
    if (run >= STATE_BYTES) ::Iris::File::store<std::uint32_t>(s.data() + 5, k::RANS_STATE_LOWER_BOUND);
    return s;
}

/// The blocks compose() wrote, for a test that points a slot elsewhere.
struct Blocks {
    Offset model = k::NULL_OFFSET, codebook = k::NULL_OFFSET, tables = k::NULL_OFFSET, streams = k::NULL_OFFSET;
};

/// A STREAM value no version of the specification defines.
constexpr k::CipherStreams UNDEFINED_STREAM = static_cast<k::CipherStreams>(7);

/// The parts a rule test composes by hand, through the block tier, so a test
/// can break any one. The defaults are level 2: one entry with a model alone.
struct Cipher {
    bool present  = true;    ///< false: TILE_TABLE.CIPHER_OFFSET is NULL_OFFSET (level 1)
    bool codebook = false;   ///< true: a codebook, its tables and its stream offsets too
    /// One row at PRECISION 16. The default sums to 65,536 with every symbol codable.
    std::vector<std::uint16_t> frequencies = {0x8000, 0x8000};
    std::uint8_t precision      = 16;
    Size         codebook_extra = 0;   ///< bytes past K x D, which COUNT must not carry
    std::size_t  stream_entries = 1;   ///< the stream offsets' COUNT; the entry's layers hold one tile
    std::vector<BYTE> stream;          ///< the tile's cipher stream; empty omits it (level 3)
    Size stream_extra = 0;             ///< bytes added to the stream's SIZE past what its lanes hold
    /// The stream offsets entry's OFFSET in place of where the stream was laid down.
    std::optional<Offset> stream_offset;
    /// The last word on the entries, after the first names compose()'s blocks.
    std::function<void(Entries&, const Blocks&)> edit;
    std::uint16_t codebook_d  = 48;    ///< values an entry; MODEL_CONTRACT_RGB_CORRECTIONS has 48 a cell
    std::uint16_t tile_length = 256;   ///< TILE_TABLE.TILE_LENGTH
    /// Rows of the entropy tables after row 0, each its own length.
    std::vector<std::vector<std::uint16_t>> more_rows;
    Size tables_extra = 0;   ///< bytes past the rows, which COUNT must not carry
    int  rows_extra   = 0;   ///< added to ROWS past the rows written
    k::CipherStreams stream_format = k::CipherStreams::CIPHER_STREAM_VQ_INDICES;   ///< the stream offsets' STREAM
    BYTE entry0 = 0;   ///< entry 0's first byte, which the specification requires to be 0
    k::CodebookDtypes dtype = k::CodebookDtypes::CODEBOOK_INT8;   ///< the codebook's DTYPE
    float multiplier = 1.0f / 32.0f;   ///< the codebook's MULTIPLIER, 1.0 for any DTYPE but CODEBOOK_INT8
};

/// Writes the cipher's blocks, then its entries, then CIPHER, and returns CIPHER's offset.
Offset compose(const Builder& builder, const Cipher& c) {
    Blocks at;
    const std::vector<BYTE> onnx(32, 0xCD);   // a stub: IFE never reads it
    at.model = builder->append(b::CipherOnnxModelCreateInfo{
        .CONTRACT = k::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS, .bytes = onnx.data(), .count = onnx.size()});
    if (c.codebook) {
        const Size width = c.dtype == k::CodebookDtypes::CODEBOOK_FP16 ? 2 : 1;
        std::vector<BYTE> values(Size{2} * c.codebook_d * width + c.codebook_extra, 0);   // entry 0 all zero
        values[0] = c.entry0;
        at.codebook = builder->append(b::CipherCodebookCreateInfo{
            .K = 2, .D = c.codebook_d, .ROLE = k::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL,
            .DTYPE = c.dtype, .MULTIPLIER = c.multiplier,
            .bytes = values.data(), .count = values.size()});
        // The tables: each row's symbol count, then every row's frequencies.
        std::vector<std::vector<std::uint16_t>> table = {c.frequencies};
        table.insert(table.end(), c.more_rows.begin(), c.more_rows.end());
        Size symbols = 0;
        for (const auto& row : table) symbols += row.size();
        std::vector<BYTE> rows(4 * table.size() + 2 * symbols + c.tables_extra, 0);
        BYTE* out = rows.data();
        for (const auto& row : table) {
            ::Iris::File::store<std::uint32_t>(out, static_cast<std::uint32_t>(row.size()));
            out += 4;
        }
        for (const auto& row : table)
            for (const std::uint16_t f : row) {
                ::Iris::File::store<std::uint16_t>(out, f);
                out += 2;
            }
        at.tables = builder->append(b::CipherEntropyTablesCreateInfo{
            .PRECISION = c.precision, .ROWS = static_cast<std::uint16_t>(table.size() + c.rows_extra),
            .bytes = rows.data(), .count = rows.size()});
        b::CipherStreamOffsetEntry tile{.OFFSET = k::NULL_TILE, .SIZE = 0};
        if (!c.stream.empty()) {
            tile.OFFSET = builder->claim(c.stream.size());
            std::memcpy(builder->base() + tile.OFFSET, c.stream.data(), c.stream.size());
            tile.SIZE = static_cast<std::uint32_t>(c.stream.size() + c.stream_extra);
            if (c.stream_offset) tile.OFFSET = *c.stream_offset;
        }
        const std::vector<b::CipherStreamOffsetEntry> tiles(c.stream_entries, tile);
        at.streams = builder->append(b::CipherStreamOffsetsCreateInfo{
            .STREAM = c.stream_format, .entries = tiles});
    }
    std::vector<b::CipherEntry> entries = {{.FIRST_LAYER = 0, .LAST_LAYER = 0,
                                            .ONNX_MODEL_OFFSET = at.model, .CODEBOOK_OFFSET = at.codebook,
                                            .ENTROPY_TABLES_OFFSET = at.tables, .STREAM_OFFSETS_OFFSET = at.streams}};
    if (c.edit) c.edit(entries, at);
    return builder->append(b::CipherCreateInfo{.entries = entries});
}

/// A Builder over a pyramid of one-row layers, `tiles[l]` tiles in layer l.
Builder pyramid_builder(const std::vector<std::uint32_t>& tiles) {
    using namespace ::Iris::File;
    // No FILE_SUMMARY: these slides compose their ciphers by hand through the
    // block tier, some deliberately broken, so no cipher run is known to name
    // in one; the summary's own cases are in ife_builder_layered_tests (SB-1.3).
    const Builder builder = Builder::create({.capacity = Size{1} << 20, .tile_frames = false, .summary = false});
    BuilderTileTableInfo table;
    table.encoding      = ::Iris::TILE_ENCODING_JPEG;
    table.format        = ::Iris::FORMAT_R8G8B8A8;
    table.extent.width  = 256 * tiles.back();
    table.extent.height = 256;
    for (std::size_t l = 0; l < tiles.size(); ++l) {
        table.extent.layers.push_back(::Iris::LayerExtent{.xTiles = tiles[l], .yTiles = 1,
                                                          .scale = static_cast<float>(l + 1)});
        table.planes.push_back(1);
    }
    builder.set_tile_table(table);
    return builder;
}

/// The slide `builder` holds, finished over `tiles` of edge `tile_length`, its
/// tile table naming `cipher_at` (NULL_OFFSET for none).
std::vector<BYTE> finished(const Builder& builder, const std::vector<std::uint32_t>& tiles, Offset cipher_at,
                           std::uint16_t tile_length = 256) {
    const std::vector<BYTE> tile(24, 0xCD);
    for (std::uint32_t l = 0; l < tiles.size(); ++l)
        for (std::uint32_t t = 0; t < tiles[l]; ++t) builder.append_tile(l, t, tile.data(), tile.size());
    const auto   offsets  = builder.tile_offsets();
    const Offset tiles_at = builder->append(b::TileOffsetsCreateInfo{.entries = offsets});
    std::vector<b::LayerExtentEntry> extents;
    for (std::size_t l = 0; l < tiles.size(); ++l)
        extents.push_back({.X_TILES = tiles[l], .Y_TILES = 1, .SCALE = static_cast<float>(l + 1), .Z_PLANES = 1});
    const Offset extents_at = builder->append(b::LayerExtentsCreateInfo{.entries = extents});
    const Offset table_at   = builder->append(b::TileTableCreateInfo{
        .ENCODING = k::TileEncodings::TILE_ENCODING_JPEG, .FORMAT = k::PixelFormats::FORMAT_R8G8B8A8,
        .CIPHER_OFFSET = cipher_at, .TILE_OFFSETS_OFFSET = tiles_at, .LAYER_EXTENTS_OFFSET = extents_at,
        .X_EXTENT = std::uint32_t{tile_length} * tiles.back(), .Y_EXTENT = tile_length, .TILE_LENGTH = tile_length});
    const Offset metadata_at = builder->append(b::MetadataCreateInfo{.MICRONS_PIXEL = 0.25f});
    builder.finalize({.tileTable = table_at, .metadata = metadata_at});
    return {builder->base(), builder->base() + builder.head()};
}

/// The smallest slide with a codec cipher composed by hand: `tiles` per layer.
std::vector<BYTE> slide(const Cipher& c, const std::vector<std::uint32_t>& tiles = {1}) {
    const Builder builder = pyramid_builder(tiles);
    const Offset cipher_at = c.present ? compose(builder, c) : k::NULL_OFFSET;
    return finished(builder, tiles, cipher_at, c.tile_length);
}

/// @p f with its header stamped `major.minor`, read as a file of that version.
std::vector<BYTE> stamped(std::vector<BYTE> f, std::uint16_t major, std::uint16_t minor) {
    ::Iris::File::store<std::uint16_t>(f.data() + b::FILE_HEADER::offset::EXTENSION_MAJOR, major);
    ::Iris::File::store<std::uint16_t>(f.data() + b::FILE_HEADER::offset::EXTENSION_MINOR, minor);
    return f;
}

bool validates(const std::vector<BYTE>& f) {
    return ::Iris::File::validate_file_structure({f.data(), f.size()}).succeeded();
}

/// Refused, and for the reason named: the message carries @p why, so a file
/// refused for some other fault does not pass as this rule's test.
bool refused(const std::vector<BYTE>& f, const char* why) {
    const auto result = ::Iris::File::validate_file_structure({f.data(), f.size()});
    if (result.succeeded()) return false;
    if (result.message.find(why) != std::string::npos) return true;
    std::fprintf(stderr, "  refused for another reason: %s\n", result.message.c_str());
    return false;
}

// ---- the levels of optionality (spec: ife-cipher) ------------------------ //
// RTM Cipher_01, through each rule section below to the Builder's.

void test_level_1_no_cipher_validates() {
    IFE_CHECK(validates(slide({.present = false})));
}

void test_level_2_a_model_alone_validates() {
    IFE_CHECK(validates(slide({})));
}

void test_level_3_codebook_with_every_tile_omitted_validates() {
    IFE_CHECK(validates(slide({.codebook = true})));
}

void test_codebook_with_a_tile_stream_validates() {
    IFE_CHECK(validates(slide({.codebook = true, .stream = one_lane()})));
}

void test_two_entries_on_their_own_layers_validate() {
    // Layer 0's entry as composed; a second entry serves layer 1 with the same model.
    IFE_CHECK(validates(slide({.edit = [](Entries& e, const Blocks& at) {
        e.push_back({.FIRST_LAYER = 1, .LAST_LAYER = 1, .ONNX_MODEL_OFFSET = at.model,
                     .CODEBOOK_OFFSET = k::NULL_OFFSET, .ENTROPY_TABLES_OFFSET = k::NULL_OFFSET,
                     .STREAM_OFFSETS_OFFSET = k::NULL_OFFSET}); }}, {1, 1})));
}

// ---- each entry's slots (spec: ife-cipher) ------------------------ //

void test_an_entry_naming_no_block_is_refused() {
    IFE_CHECK(refused(slide({.edit = [](Entries& e, const Blocks&) {
        e[0].ONNX_MODEL_OFFSET = k::NULL_OFFSET; }}), "names no block"));
}

void test_a_codebook_without_a_model_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .edit = [](Entries& e, const Blocks&) {
        e[0].ONNX_MODEL_OFFSET = k::NULL_OFFSET; }}), "CODEBOOK_OFFSET without an ONNX_MODEL_OFFSET"));
}

void test_tables_without_a_codebook_validate() {
    // A model and tables alone, as a layer whose tile streams are coded against them.
    IFE_CHECK(validates(slide({.codebook = true, .edit = [](Entries& e, const Blocks&) {
        e[0].CODEBOOK_OFFSET = k::NULL_OFFSET; e[0].STREAM_OFFSETS_OFFSET = k::NULL_OFFSET; }})));
}

void test_a_vq_stream_without_a_codebook_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .edit = [](Entries& e, const Blocks&) {
        e[0].CODEBOOK_OFFSET = k::NULL_OFFSET; }}), "VQ index streams without a CODEBOOK_OFFSET"));
}

void test_stream_offsets_without_tables_are_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .edit = [](Entries& e, const Blocks&) {
        e[0].ENTROPY_TABLES_OFFSET = k::NULL_OFFSET; }}), "STREAM_OFFSETS_OFFSET without an ENTROPY_TABLES_OFFSET"));
}

void test_a_slot_naming_another_kind_of_block_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .edit = [](Entries& e, const Blocks& at) {
        e[0].ONNX_MODEL_OFFSET = at.codebook; }}), "carries recovery tag"));
}

void test_last_layer_past_the_pyramid_is_refused() {
    IFE_CHECK(refused(slide({.edit = [](Entries& e, const Blocks&) { e[0].LAST_LAYER = 1; }}), "of a pyramid of 1"));
}

void test_first_layer_after_the_last_is_refused() {
    IFE_CHECK(refused(slide({.edit = [](Entries& e, const Blocks&) {
        e[0].FIRST_LAYER = 1; e[0].LAST_LAYER = 0; }}, {1, 1}), "serves layers 1 to 0"));
}

void test_two_entries_serving_one_layer_are_refused() {
    IFE_CHECK(refused(slide({.edit = [](Entries& e, const Blocks&) { e.push_back(e[0]); }}),
                      "serves layer 0, which entry 0 also serves"));
}

// ---- payload structure (spec: ife-cipher-codebook, -entropy-tables, ------- //
// ---- -stream-offsets) ----------------------------------------------------- //

void test_codebook_count_other_than_k_by_d_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .codebook_extra = 1}), "where K x D needs 96"));
}

void test_frequencies_short_of_the_precision_are_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .frequencies = {0x8000, 0x7FFF}}), "sums to 65535"));
}

void test_a_zero_frequency_is_refused() {
    // Sums to 2^16 with one symbol uncodable.
    IFE_CHECK(refused(slide({.codebook = true, .frequencies = {0x8000, 0x8000, 0}}), "a frequency of 0"));
}

void test_tables_whose_symbols_are_not_the_codebooks_k_are_refused() {
    // Four symbols summing to 2^16, every one codable, against a codebook of K 2.
    IFE_CHECK(refused(slide({.codebook = true, .frequencies = {0x4000, 0x4000, 0x4000, 0x4000}}),
                      "row 0 has 4 symbols where its codebook has K 2"));
}

void test_rows_of_different_lengths_validate() {
    // Row 0 codes the VQ indices; later rows, each its own length, are another stream's.
    IFE_CHECK(validates(slide({.codebook = true, .more_rows = {{0x4000, 0x4000, 0x4000, 0x4000},
                                                               {0x8000, 0x4000, 0x2000, 0x1000, 0x1000}}})));
}

void test_a_row_of_one_symbol_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .frequencies = {0x4000, 0x4000}, .precision = 15,
                             .more_rows = {{0x8000}}}), "row 1 has 1 symbol"));
}

void test_tables_count_other_than_their_rows_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .tables_extra = 1}), "hold 9 bytes where their rows need 8"));
}

void test_rows_past_the_symbol_counts_written_are_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .rows_extra = 3}), "short of the symbol counts of their 4 rows"));
}

// ---- the model contract (spec: ife-model-contract-rgb-corrections) ------- //

void test_a_codebook_whose_d_is_not_the_contracts_48_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .codebook_d = 24}), "has D 24 where its model's contract needs 48"));
}

void test_a_tile_length_not_a_multiple_of_4_validates_without_a_cipher() {
    // The control for the next test: the slide is otherwise valid.
    IFE_CHECK(validates(slide({.present = false, .tile_length = 254})));
}

void test_a_tile_length_not_a_multiple_of_4_is_refused_under_the_rgb_contract() {
    IFE_CHECK(refused(slide({.tile_length = 254}), "tile length 254 is not a multiple of 4"));
}

void test_stream_offsets_count_other_than_the_entrys_tiles_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .stream_entries = 2}), "locate 2 cipher streams for the 1 tiles"));
}

void test_a_stream_format_no_version_defines_is_refused() {
    // A reader could not slice such streams, so a file of a version this
    // build implements may not name one (spec: ife-cipher-stream-offsets).
    IFE_CHECK(refused(slide({.codebook = true, .stream_format = UNDEFINED_STREAM}), "name stream format 7"));
}

void test_stream_size_disagreeing_with_its_lanes_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .stream = one_lane(), .stream_extra = 1}),
                      "is 12 bytes where its lanes need 11"));
}

void test_stream_with_no_lanes_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .stream = std::vector<BYTE>(1, 0)}), "declares 0 lanes"));
}

// R-10.20.24 (RTM Cipher_01): a cipher stream may not start inside the file
// header, as a tile's stream may not, and as the census judges either one
// that does to be dangling.
void test_a_stream_starting_inside_the_file_header_is_refused() {
    constexpr Offset INSIDE_THE_HEADER = 1;   // one byte past the file's start, inside every version's header
    const auto f = slide({.codebook = true, .stream = one_lane(), .stream_offset = INSIDE_THE_HEADER});
    IFE_CHECK(refused(f, "tile 0's cipher stream (OFFSET 1, SIZE 11) starts inside the file header"));
    // The Parser refuses it too, as its tile() refuses a tile there, though a
    // caller hands it bytes it has not validated.
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 7;
    const ::Iris::Result lanes_read = parser.cipher_lanes(0, 0, lanes, count);
    IFE_CHECK(lanes_read.code_as<::Iris::File::FileError>() == ::Iris::File::FileError::BAD_TILE_ENTRY);
    IFE_CHECK(lanes_read.message.find("starts inside the file header") != std::string::npos);
    IFE_CHECK(count == 7);   // nothing written on a refusal
}

// RTM Cipher_01, Cipher_02
/// The size of each lane the Parser slices from layer 0's tile 0 of @p f, or none when it refuses.
std::vector<std::size_t> sliced_lane_sizes(const std::vector<BYTE>& f) {
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 0;
    const ::Iris::Result sliced = parser.cipher_lanes(0, 0, lanes, count);
    if (sliced.failed()) return {};
    std::vector<std::size_t> sizes;
    for (std::uint8_t l = 0; l < count; ++l) sizes.push_back(lanes[l].size());
    return sizes;
}

// R-10.20.22 (RTM Cipher_01, Cipher_02): IFE frames a VQ index stream's lanes
// and leaves what their bytes decode to, the rANS coder's rules among it, to
// the stream's decoder, which reads the coder's parameters IFE names.
void test_a_lane_shorter_than_a_coder_state_is_framed_and_left_to_its_decoder() {
    constexpr auto RUN = static_cast<std::uint32_t>(STATE_BYTES - 1);
    const auto f = slide({.codebook = true, .stream = one_lane(RUN)});
    IFE_CHECK(validates(f));
    IFE_CHECK(sliced_lane_sizes(f) == std::vector<std::size_t>{RUN});
}

void test_a_lane_with_a_partial_refill_is_framed_and_left_to_its_decoder() {
    constexpr auto RUN = static_cast<std::uint32_t>(STATE_BYTES + REFILL_BYTES + 1);   // a byte past a whole word
    const auto f = slide({.codebook = true, .stream = one_lane(RUN)});
    IFE_CHECK(validates(f));
    IFE_CHECK(sliced_lane_sizes(f) == std::vector<std::size_t>{RUN});
}

// RTM Cipher_01, Cipher_02
// The two rules of ife-cipher-codebook a reader relies on: a NULL_TILE stream
// decodes as entry 0, so entry 0 corrects nothing; and MULTIPLIER multiplies
// CODEBOOK_INT8 values alone.
void test_a_codebook_whose_entry_0_is_not_zero_is_refused() {
    IFE_CHECK(refused(slide({.codebook = true, .entry0 = 1}), "entry 0 holds 1 at byte 0"));
}

void test_an_fp16_codebook_with_a_multiplier_other_than_1_is_refused() {
    IFE_CHECK(validates(slide({.codebook = true, .dtype = k::CodebookDtypes::CODEBOOK_FP16, .multiplier = 1.0f})));
    IFE_CHECK(refused(slide({.codebook = true, .dtype = k::CodebookDtypes::CODEBOOK_FP16, .multiplier = 0.5f}),
                      "MULTIPLIER 0.5 where DTYPE 2 needs 1.0"));
}

// R-10.20.22 (RTM Cipher_01, Cipher_02): an initial state below the coder's
// lower bound is the decoder's to refuse.
void test_a_lane_whose_state_starts_below_the_coders_bound_is_framed_and_left_to_its_decoder() {
    std::vector<BYTE> stream = one_lane();
    ::Iris::File::store<std::uint32_t>(stream.data() + 5, k::RANS_STATE_LOWER_BOUND - 1);
    const auto f = slide({.codebook = true, .stream = stream});
    IFE_CHECK(validates(f));
    IFE_CHECK(sliced_lane_sizes(f) == std::vector<std::size_t>{STATE_BYTES + REFILL_BYTES});
}

// ---- the Builder, appending to a slide already written (R-10.20.5) -------- //
// RTM Cipher_02, with the Parser's lanes and entries below.

const std::vector<BYTE> LANE0 = lane_run(2), LANE1 = lane_run(1);
const std::vector<std::span<const BYTE>> LANES = {LANE0, LANE1};
const std::vector<BYTE> ONNX(32, 0xCD), VALUES(2 * 48, 0);
const std::vector<std::uint16_t> FREQUENCIES = {0x8000, 0x8000};

::Iris::File::CipherCodebookInfo codebook_info(std::span<const ::Iris::File::CipherTileLanes> tiles) {
    return {.k = 2, .d = 48, .multiplier = 1.0f / 32.0f, .values = VALUES, .frequencies = FREQUENCIES, .tiles = tiles};
}

std::vector<BYTE> plain_slide(const std::vector<std::uint32_t>& tiles = {2}) {
    return finished(pyramid_builder(tiles), tiles, k::NULL_OFFSET);
}

/// A slide on disk, for the mapping and the Parser.
std::filesystem::path written(const std::vector<BYTE>& f, const char* name) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(f.data()),
                                                static_cast<std::streamsize>(f.size()));
    return path;
}

/// The slide's bytes as the file now holds them; empty, with the reason on
/// stderr, if it cannot be read whole (ife_read_file).
std::vector<BYTE> read_back(const std::filesystem::path& path) {
    return ife_read_file(path.string());
}

/// The slide mapped writable as Iris-Slide maps it: its own memory, with room past its end.
::Iris::Memory mapped(const std::filesystem::path& path, Size size) {
    ::Iris::Memory memory;
    IFE_CHECK(::Iris::create_memory({.capacity = static_cast<std::size_t>(size + (Size{1} << 20)),
                                     .filepath = path}, memory).succeeded());
    return memory;
}

/// Iris-Slide's side of the append, as it appends the clinical stream: a
/// Builder on its memory at FILE_SIZE lays the cipher down in place; then
/// FILE_SIZE, the tile table's CIPHER_OFFSET last, and the file's length.
struct Appended {
    std::filesystem::path path;
    ::Iris::File::CipherRunPlacement placed;
};
Appended appended(const char* name, std::span<const ::Iris::File::CipherEntryInfo> entries,
                  const std::vector<std::uint32_t>& tiles = {2}) {
    const auto slide_bytes = plain_slide(tiles);
    const auto path = written(slide_bytes, name);
    const ::Iris::Memory memory = mapped(path, slide_bytes.size());
    ::Iris::File::CipherRunPlacement placed{};
    {
        const Builder builder = Builder::create({.memory = &memory, .head = slide_bytes.size()});
        const ::Iris::Result appended_cipher = builder.append_cipher(entries, placed);
        IFE_CHECK(appended_cipher.succeeded());
    }
    BYTE* base = memory.base();
    ::Iris::File::store<std::uint64_t>(base + b::FILE_HEADER::offset::FILE_SIZE, placed.at + placed.total);
    const Offset table = ::Iris::File::load<std::uint64_t>(base + b::FILE_HEADER::offset::TILE_TABLE_OFFSET);
    ::Iris::File::store<std::uint64_t>(base + table + b::TILE_TABLE::offset::CIPHER_OFFSET, placed.at);
    // Unmapped before the resize, since Windows refuses SetEndOfFile on a file
    // with a mapped view: the order Iris::Memory::truncate_file documents.
    memory.close();
    std::filesystem::resize_file(path, placed.at + placed.total);
    return {path, placed};
}

void test_a_cipher_appended_in_place_validates() {
    const std::vector<::Iris::File::CipherTileLanes> tiles = {LANES, {}};   // tile 1 omitted
    const auto book = codebook_info(tiles);
    const std::vector<::Iris::File::CipherEntryInfo> entries = {{.model = ONNX, .codebook = &book}};
    const auto a = appended("ife_cipher_tests_append.iris", entries);
    const auto f = read_back(a.path);
    IFE_CHECK(a.placed.at == plain_slide().size());
    IFE_CHECK(f.size() == a.placed.at + a.placed.total);
    // The cipher streams follow the run, which is all FILE_SUMMARY's pair spans.
    IFE_CHECK(a.placed.runSize > 0 && a.placed.runSize < a.placed.total);
    IFE_CHECK(validates(f));
    std::filesystem::remove(a.path);
}

void test_a_model_alone_appends_with_no_streams() {
    const std::vector<::Iris::File::CipherEntryInfo> entries = {{.model = ONNX}};
    const auto a = appended("ife_cipher_tests_model.iris", entries);
    IFE_CHECK(a.placed.runSize == a.placed.total);
    IFE_CHECK(validates(read_back(a.path)));
    std::filesystem::remove(a.path);
}

void test_a_builder_on_a_callers_memory_leaves_the_header_to_it() {
    const auto slide_bytes = plain_slide();
    const auto path = written(slide_bytes, "ife_cipher_tests_header.iris");
    {
        const ::Iris::Memory memory = mapped(path, slide_bytes.size());
        const Builder builder = Builder::create({.memory = &memory, .head = slide_bytes.size()});
        IFE_CHECK(builder.head() == slide_bytes.size());
        // The bytes before the head are the caller's, header included.
        IFE_CHECK(throws<std::logic_error>([&builder] { builder.finalize({}); }));
        IFE_CHECK(throws<std::logic_error>([&builder] { builder->seal(b::FileHeaderCreateInfo{}); }));
        // A head inside the header, or past the memory, is refused.
        IFE_CHECK(throws<std::invalid_argument>([&memory] { Builder::create({.memory = &memory, .head = 0}); }));
        IFE_CHECK(throws<std::invalid_argument>([&memory] {
            Builder::create({.memory = &memory, .head = memory.capacity() + 1}); }));
        // A caller's arena that is not mapped.
        const ::Iris::Memory unmapped;
        IFE_CHECK(throws<std::invalid_argument>([&unmapped, &slide_bytes] {
            Builder::create({.memory = &unmapped, .head = slide_bytes.size()}); }));
        memory.close();
    }
    // After the unmap, as in appended(), since Windows refuses to resize a mapped file.
    std::filesystem::resize_file(path, slide_bytes.size());
    IFE_CHECK(read_back(path) == slide_bytes);   // nothing written, nothing moved
    std::filesystem::remove(path);
}

// R-10.20.20 (RTM Cipher_02): append_cipher is the Builder's first call to
// return a Result, IFE's code and the offending value, rather than throw.
static_assert(noexcept(std::declval<const Builder&>().append_cipher(
                  std::span<const ::Iris::File::CipherEntryInfo>{},
                  std::declval<::Iris::File::CipherRunPlacement&>())),
              "Builder::append_cipher is a public boundary: noexcept, returning a Result");

void test_append_cipher_returns_the_failure_with_its_code() {
    using ::Iris::File::FileError;
    const std::vector<::Iris::File::CipherEntryInfo> entries = {{.model = ONNX}};
    // After finalize, BUILDER_FINALIZED, and the placement left as it was.
    const Builder sealed = pyramid_builder({1});
    (void)finished(sealed, {1}, k::NULL_OFFSET);
    ::Iris::File::CipherRunPlacement placed{.at = 7};
    const ::Iris::Result late = sealed.append_cipher(entries, placed);
    IFE_CHECK(late.code_as<FileError>() == FileError::BUILDER_FINALIZED &&
              late.message.find("after finalize") != std::string::npos && placed.at == 7);
    // A model larger than the arena, ARENA_EXHAUSTED, naming the claim.
    const Builder cramped = Builder::create({.capacity = Size{1} << 16, .tile_frames = false});
    const std::vector<BYTE> large(Size{1} << 20, 0xCD);
    const std::vector<::Iris::File::CipherEntryInfo> too_large = {{.model = large}};
    const ::Iris::Result full = cramped.append_cipher(too_large, placed);
    IFE_CHECK(full.code_as<FileError>() == FileError::ARENA_EXHAUSTED &&
              full.message.find("exhausted") != std::string::npos && placed.at == 7);
}

void test_append_cipher_refuses_malformed_input_and_claims_nothing() {
    const Builder builder = pyramid_builder({2});
    const auto refused_by = [&builder](const std::vector<::Iris::File::CipherEntryInfo>& entries, const char* why) {
        const Offset head = builder.head();
        ::Iris::File::CipherRunPlacement placed{.at = 7};
        const ::Iris::Result result = builder.append_cipher(entries, placed);
        const bool named = result.code_as<::Iris::File::FileError>() == ::Iris::File::FileError::CONFORMANCE &&
                           result.message.find(why) != std::string::npos;
        if (!named) std::fprintf(stderr, "  append_cipher: %s\n", result.message.c_str());
        return named && builder.head() == head && placed.at == 7;   // nothing claimed, nothing written
    };
    const std::vector<::Iris::File::CipherTileLanes> tiles = {LANES, {}};
    IFE_CHECK(refused_by({}, "no entries"));
    IFE_CHECK(refused_by({{}}, "names no block"));
    auto book = codebook_info(tiles);
    IFE_CHECK(refused_by({{.codebook = &book}}, "a codebook needs its entry's ONNX model"));
    IFE_CHECK(refused_by({{.firstLayer = 1, .lastLayer = 0, .model = ONNX}}, "reversed"));
    const std::vector<BYTE> short_values(10, 0);
    book.values = short_values;
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "K x D"));
    book = codebook_info(tiles);
    std::vector<BYTE> nonzero = VALUES;
    nonzero[3] = 1;
    book.values = nonzero;
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "codebook entry 0 holds 1 at byte 3"));
    book = codebook_info(tiles);
    const std::vector<BYTE> wide(Size{2} * 48 * 2, 0);
    book.dtype = k::CodebookDtypes::CODEBOOK_FP16;
    book.values = wide;
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "MULTIPLIER 0.03125 where DTYPE 2 needs 1.0"));
    book = codebook_info(tiles);
    const std::vector<std::uint16_t> three = {0x8000, 0x4000, 0x4000};
    book.frequencies = three;
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "frequencies"));
    book = codebook_info(tiles);
    const std::vector<BYTE> narrow(Size{2} * 24, 0);
    book.d = 24;
    book.values = narrow;
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "D 24 where its model's contract needs 48"));
    // A DTYPE no version defines.
    book = codebook_info(tiles);
    book.dtype = k::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED;
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "codebook DTYPE 0 is undefined"));
    // More lanes than LANES, a u8, can count.
    constexpr std::size_t LANES_PAST_A_U8 = 256;
    const std::vector<BYTE> lane = lane_run(0);
    const std::vector<std::span<const BYTE>> many_lanes(LANES_PAST_A_U8, lane);
    const std::vector<::Iris::File::CipherTileLanes> many_tiles = {many_lanes, {}};
    book = codebook_info(many_tiles);
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "tile 0 has 256 lanes; LANES is a u8"));
    // A stream longer than its entry's SIZE, a u24, can hold.
    constexpr std::size_t REFILLS_PAST_A_U24 = 0xFFFFFF / REFILL_BYTES;   // past SIZE's 24 bits with the framing
    const std::vector<BYTE> long_lane = lane_run(REFILLS_PAST_A_U24);
    const std::vector<std::span<const BYTE>> long_lanes = {long_lane};
    const std::vector<::Iris::File::CipherTileLanes> long_tiles = {long_lanes, {}};
    book = codebook_info(long_tiles);
    IFE_CHECK(refused_by({{.model = ONNX, .codebook = &book}}, "past SIZE's 24 bits"));
    // Two entries serving one layer.
    IFE_CHECK(refused_by({{.firstLayer = 0, .lastLayer = 0, .model = ONNX},
                          {.firstLayer = 0, .lastLayer = 0, .model = ONNX}},
                         "entries[1]: serves layer 0, which entries[0] also serves"));
}

// R-10.20.22 (RTM Cipher_02): the Builder frames whatever lanes its caller
// coded; a run shorter than a coder's state and a state below its bound are the
// decoder's to refuse.
void test_the_builder_frames_lanes_whatever_their_coder_state() {
    const std::vector<BYTE> cut(STATE_BYTES - 1, 0);
    std::vector<BYTE> low = lane_run(1);
    ::Iris::File::store<std::uint32_t>(low.data(), k::RANS_STATE_LOWER_BOUND - 1);
    const std::vector<std::span<const BYTE>> coded = {cut, low};
    const std::vector<::Iris::File::CipherTileLanes> tiles = {coded, {}};
    const auto book = codebook_info(tiles);
    const std::vector<::Iris::File::CipherEntryInfo> entries = {{.model = ONNX, .codebook = &book}};
    const auto a = appended("ife_cipher_tests_coder_free.iris", entries);
    ::Iris::File::Parser parser;
    IFE_CHECK(::Iris::File::create_parser({.filepath = a.path}, parser).succeeded());
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 0;
    const ::Iris::Result sliced = parser.cipher_lanes(0, 0, lanes, count);
    IFE_CHECK(sliced.succeeded() && count == 2);
    IFE_CHECK(lanes[0].size() == cut.size() && lanes[1].size() == low.size());
    parser = {};   // the mapping released before the file is removed, as Windows requires
    std::filesystem::remove(a.path);
}

void test_the_parser_hands_out_each_lane() {
    const std::vector<::Iris::File::CipherTileLanes> tiles = {LANES, {}};
    const auto book = codebook_info(tiles);
    const std::vector<::Iris::File::CipherEntryInfo> entries = {{.model = ONNX, .codebook = &book}};
    const auto a = appended("ife_cipher_tests_lanes.iris", entries);
    ::Iris::File::Parser parser;
    IFE_CHECK(::Iris::File::create_parser({.filepath = a.path}, parser).succeeded());
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 0;
    IFE_CHECK(parser.cipher_lanes(0, 0, lanes, count).succeeded());
    IFE_CHECK(count == 2);
    IFE_CHECK(lanes[0].size() == LANE0.size() && std::memcmp(lanes[0].data(), LANE0.data(), LANE0.size()) == 0);
    IFE_CHECK(lanes[1].size() == LANE1.size() && std::memcmp(lanes[1].data(), LANE1.data(), LANE1.size()) == 0);
    // An omitted stream is no lanes, an expected outcome: every cell is entry 0.
    count = 9;
    IFE_CHECK(parser.cipher_lanes(0, 1, lanes, count).succeeded() && count == 0);
    // Too little room for the lanes is refused, naming how many.
    std::array<std::span<const BYTE>, 1> one{};
    const auto cramped = parser.cipher_lanes(0, 0, one, count);
    IFE_CHECK(!cramped.succeeded() && cramped.message.find("2 lanes") != std::string::npos);
    // A tile the slide does not have.
    IFE_CHECK(parser.cipher_lanes(0, 2, lanes, count).code_as<::Iris::File::FileError>() ==
              ::Iris::File::FileError::NO_SUCH_TILE);
    parser = {};
    std::filesystem::remove(a.path);
}

void test_two_entries_each_serve_their_own_layers() {
    // Layer 0 holds one tile and layer 1 two; each entry's stream offsets cover its own layer's tiles.
    const std::vector<::Iris::File::CipherTileLanes> coarse = {LANES};
    const std::vector<std::span<const BYTE>> fine_lanes = {LANE1};
    const std::vector<::Iris::File::CipherTileLanes> fine = {{}, fine_lanes};
    const auto coarse_book = codebook_info(coarse), fine_book = codebook_info(fine);
    const std::vector<::Iris::File::CipherEntryInfo> entries = {
        {.firstLayer = 0, .lastLayer = 0, .model = ONNX, .codebook = &coarse_book},
        {.firstLayer = 1, .lastLayer = 1, .model = ONNX, .codebook = &fine_book}};
    const auto a = appended("ife_cipher_tests_layers.iris", entries, {1, 2});
    IFE_CHECK(validates(read_back(a.path)));
    ::Iris::File::Parser parser;
    IFE_CHECK(::Iris::File::create_parser({.filepath = a.path}, parser).succeeded());
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 0;
    IFE_CHECK(parser.cipher_lanes(0, 0, lanes, count).succeeded() && count == 2);
    IFE_CHECK(parser.cipher_lanes(1, 0, lanes, count).succeeded() && count == 0);
    IFE_CHECK(parser.cipher_lanes(1, 1, lanes, count).succeeded() && count == 1);
    IFE_CHECK(lanes[0].size() == LANE1.size() && std::memcmp(lanes[0].data(), LANE1.data(), LANE1.size()) == 0);
    parser = {};
    std::filesystem::remove(a.path);
}

void test_a_slide_without_a_cipher_has_no_lanes() {
    const auto path = written(plain_slide(), "ife_cipher_tests_plain.iris");
    ::Iris::File::Parser parser;
    IFE_CHECK(::Iris::File::create_parser({.filepath = path}, parser).succeeded());
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 9;
    IFE_CHECK(parser.cipher_lanes(0, 0, lanes, count).succeeded() && count == 0);
    parser = {};
    std::filesystem::remove(path);
}

// ---- the Parser's entries (spec: ife-cipher) -------------------- //
// R-10.20.16 (RTM Cipher_02).

// RTM Cipher_02
/// What an entropy-table accessor's output holds before a call, so a refusal is seen to leave it.
constexpr std::uint32_t UNTOUCHED_COUNT     = 0xFFFFFFFF;
constexpr std::uint16_t UNTOUCHED_FREQUENCY = 0xFFFF;
const BYTE              UNTOUCHED_BYTE      = 0;

// RTM Cipher_02
/// Whether row @p r of @p tables reads, and holds @p expected as little-endian u16 frequencies.
bool holds(const ::Iris::File::CipherEntryView::EntropyTables& tables, std::uint16_t r,
           const std::vector<std::uint16_t>& expected) {
    std::span<const BYTE> row;
    const ::Iris::Result read = tables.row(r, row);
    if (read.failed()) return false;
    if (row.size() != 2 * expected.size()) return false;
    for (std::size_t s = 0; s < expected.size(); ++s)
        if (::Iris::File::load<std::uint16_t>(row.data() + 2 * s) != expected[s]) return false;
    return true;
}

bool same_bytes(std::span<const BYTE> bytes, const std::vector<BYTE>& expected) {
    return bytes.size() == expected.size() && std::memcmp(bytes.data(), expected.data(), expected.size()) == 0;
}

void test_the_parser_reads_the_entry_serving_a_layer() {
    const std::vector<::Iris::File::CipherTileLanes> tiles = {LANES, {}};
    const auto book = codebook_info(tiles);
    const std::vector<::Iris::File::CipherEntryInfo> entries = {{.model = ONNX, .codebook = &book}};
    const auto a = appended("ife_cipher_tests_entry.iris", entries);
    ::Iris::File::Parser parser;
    IFE_CHECK(::Iris::File::create_parser({.filepath = a.path}, parser).succeeded());
    std::optional<::Iris::File::CipherEntryView> entry;
    IFE_CHECK(parser.cipher_entry(0, entry).succeeded());
    IFE_CHECK(entry.has_value());
    if (entry) {
        IFE_CHECK(entry->firstLayer == 0 && entry->lastLayer == 0);
        IFE_CHECK(entry->model.has_value() &&
                  entry->model->contract == k::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS &&
                  same_bytes(entry->model->bytes, ONNX));
        IFE_CHECK(entry->codebook.has_value() && entry->codebook->k == 2 && entry->codebook->d == 48 &&
                  entry->codebook->role == k::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL &&
                  entry->codebook->dtype == k::CodebookDtypes::CODEBOOK_INT8 &&
                  entry->codebook->multiplier == 1.0f / 32.0f && same_bytes(entry->codebook->values, VALUES));
        IFE_CHECK(entry->entropyTables.has_value() && entry->entropyTables->precision == book.precision &&
                  entry->entropyTables->rowCount == 1 && holds(*entry->entropyTables, 0, FREQUENCIES));
        IFE_CHECK(entry->streams == k::CipherStreams::CIPHER_STREAM_VQ_INDICES);
    }
    parser = {};
    std::filesystem::remove(a.path);
}

void test_a_model_alone_reads_with_its_other_slots_empty() {
    const std::vector<::Iris::File::CipherEntryInfo> entries = {{.model = ONNX}};
    const auto a = appended("ife_cipher_tests_entry_model.iris", entries);
    ::Iris::File::Parser parser;
    IFE_CHECK(::Iris::File::create_parser({.filepath = a.path}, parser).succeeded());
    std::optional<::Iris::File::CipherEntryView> entry;
    IFE_CHECK(parser.cipher_entry(0, entry).succeeded() && entry.has_value());
    if (entry)
        IFE_CHECK(entry->model.has_value() && same_bytes(entry->model->bytes, ONNX) && !entry->codebook &&
                  !entry->entropyTables && !entry->streams);
    parser = {};
    std::filesystem::remove(a.path);
}

void test_the_parser_reads_each_row_at_its_own_length() {
    const std::vector<std::uint16_t> row1 = {0x4000, 0x4000, 0x4000, 0x4000};
    const std::vector<std::uint16_t> row2 = {0x8000, 0x4000, 0x2000, 0x1000, 0x1000};
    const auto f = slide({.codebook = true, .more_rows = {row1, row2}});
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::optional<::Iris::File::CipherEntryView> entry;
    IFE_CHECK(parser.cipher_entry(0, entry).succeeded());
    IFE_CHECK(entry && entry->entropyTables && entry->entropyTables->rowCount == 3);
    if (entry && entry->entropyTables && entry->entropyTables->rowCount == 3) {
        const auto& tables = *entry->entropyTables;
        IFE_CHECK(holds(tables, 0, {0x8000, 0x8000}));
        IFE_CHECK(holds(tables, 1, row1));
        IFE_CHECK(holds(tables, 2, row2));
        // Each row's own length, and each frequency, read in place.
        std::uint32_t symbols1 = 0, symbols2 = 0;
        const ::Iris::Result counted1 = tables.symbols(1, symbols1);
        const ::Iris::Result counted2 = tables.symbols(2, symbols2);
        IFE_CHECK(counted1.succeeded() && symbols1 == row1.size());
        IFE_CHECK(counted2.succeeded() && symbols2 == row2.size());
        std::uint16_t first = 0, last = 0;
        const ::Iris::Result read_first = tables.frequency(2, 0, first);
        const ::Iris::Result read_last = tables.frequency(2, 4, last);
        IFE_CHECK(read_first.succeeded() && first == row2[0]);
        IFE_CHECK(read_last.succeeded() && last == row2[4]);
        // Past the rows, or past a row's symbols, NO_SUCH_ROW naming the index, and the output untouched.
        using ::Iris::File::FileError;
        std::span<const BYTE> past_row{&UNTOUCHED_BYTE, 1};
        std::uint32_t past_symbols = UNTOUCHED_COUNT;
        std::uint16_t past_frequency = UNTOUCHED_FREQUENCY;
        const ::Iris::Result row3 = tables.row(3, past_row);
        const ::Iris::Result symbols3 = tables.symbols(3, past_symbols);
        const ::Iris::Result symbol5 = tables.frequency(2, 5, past_frequency);
        IFE_CHECK(row3.code_as<FileError>() == FileError::NO_SUCH_ROW && row3.message.find("row 3") != std::string::npos &&
                  past_row.data() == &UNTOUCHED_BYTE);
        IFE_CHECK(symbols3.code_as<FileError>() == FileError::NO_SUCH_ROW && past_symbols == UNTOUCHED_COUNT);
        IFE_CHECK(symbol5.code_as<FileError>() == FileError::NO_SUCH_ROW && symbol5.message.find("symbol 5") != std::string::npos &&
                  past_frequency == UNTOUCHED_FREQUENCY);
    }
}

void test_a_layer_no_entry_serves_reads_as_none() {
    // One entry serving layer 0 of a two-layer pyramid.
    const auto f = slide({}, {1, 1});
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::optional<::Iris::File::CipherEntryView> entry = ::Iris::File::CipherEntryView{.firstLayer = 7};
    IFE_CHECK(parser.cipher_entry(1, entry).succeeded() && !entry);
    IFE_CHECK(parser.cipher_entry(0, entry).succeeded() && entry && entry->model);
    // A layer the slide does not have, which leaves the output as it was.
    const auto missing = parser.cipher_entry(2, entry);
    IFE_CHECK(missing.code_as<::Iris::File::FileError>() == ::Iris::File::FileError::NO_SUCH_TILE &&
              missing.message.find("layer 2") != std::string::npos && entry && entry->model);
}

void test_a_slide_without_a_cipher_has_no_entry() {
    const auto f = plain_slide();
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::optional<::Iris::File::CipherEntryView> entry = ::Iris::File::CipherEntryView{};
    IFE_CHECK(parser.cipher_entry(0, entry).succeeded() && !entry);
}

// ---- the cipher across versions (IfeVersionGate) ------------------------- //
// RTM Cipher_01, Cipher_02.

void test_a_newer_files_stream_format_is_left_to_its_decoder() {
    // Refused at 1.1 (test_a_stream_format_no_version_defines_is_refused); a
    // newer version may define format 7, so its file validates.
    IFE_CHECK(validates(stamped(slide({.codebook = true, .stream_format = UNDEFINED_STREAM}), 1, 2)));
}

void test_lanes_of_a_stream_format_this_build_cannot_slice_are_refused_naming_it() {
    // The newer file above validates, but its format-7 streams have no lanes
    // this build can slice: refused, naming the STREAM value it found.
    const auto f = stamped(slide({.codebook = true, .stream_format = UNDEFINED_STREAM}), 1, 2);
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 9;
    const auto read = parser.cipher_lanes(0, 0, lanes, count);
    IFE_CHECK(read.code_as<::Iris::File::FileError>() == ::Iris::File::FileError::CONFORMANCE &&
              read.message.find("STREAM 7") != std::string::npos);
    IFE_CHECK(count == 9);   // written only on success
}

void test_a_1_0_cipher_is_reserved_and_names_no_entry() {
    // At 1.0 the codec cipher is reserved: every field of its entries is 1.1's,
    // so a 1.0 reader of the same bytes finds no entry and no lanes.
    const auto f = stamped(slide({}), 1, 0);
    IFE_CHECK(validates(f));
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::optional<::Iris::File::CipherEntryView> entry = ::Iris::File::CipherEntryView{};
    IFE_CHECK(parser.cipher_entry(0, entry).succeeded() && !entry);
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 9;
    IFE_CHECK(parser.cipher_lanes(0, 0, lanes, count).succeeded() && count == 0);
}

void test_a_1_0_file_carrying_the_reserved_header_alone_is_refused() {
    // R-10.20.28 (RTM Cipher_01): 1.0 reserved the codec cipher as the universal
    // header alone, VALIDATION and RECOVERY. Read as the array it now is, such a
    // block has no array header, so a 1.0 file that carries one fails validation
    // (spec, Codec Cipher).
    // The universal header ends where the array header's STRIDE begins: 10 bytes.
    constexpr Size RESERVED_HEADER = b::CIPHER::offset::STRIDE;
    const Builder builder = pyramid_builder({1});
    const Offset  at      = builder->claim(RESERVED_HEADER);
    ::Iris::File::store<std::uint64_t>(builder->base() + at + b::CIPHER::offset::VALIDATION, at);
    ::Iris::File::store<std::uint16_t>(builder->base() + at + b::CIPHER::offset::RECOVERY,
                                       static_cast<std::uint16_t>(k::RecoveryCodes::RECOVER_CIPHER));
    // Refused at the array header: the bytes after the reserved block are read as
    // STRIDE and COUNT, and the message names the block.
    IFE_CHECK(refused(stamped(finished(builder, {1}, at), 1, 0), "CIPHER."));
}

void test_a_codebook_breaking_its_layout_is_not_read() {
    // COUNT one byte past K x D: refused before a span of the wrong length is handed out.
    const auto f = slide({.codebook = true, .codebook_extra = 1});
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::optional<::Iris::File::CipherEntryView> entry = ::Iris::File::CipherEntryView{.firstLayer = 7};
    const auto read = parser.cipher_entry(0, entry);
    IFE_CHECK(read.code_as<::Iris::File::FileError>() == ::Iris::File::FileError::CONFORMANCE &&
              read.message.find("where K x D needs 96") != std::string::npos);
    IFE_CHECK(entry && entry->firstLayer == 7);   // written only on success
}

void test_a_slot_naming_a_block_of_another_kind_is_refused_naming_it() {
    // R-10.20.21 (RTM Cipher_02): the Parser runs without validate_deep, so a
    // slot that names a block of another kind is refused where it is read:
    // CONFORMANCE, naming the slot, the block's offset and the check that failed.
    Offset model_at = k::NULL_OFFSET, streams_at = k::NULL_OFFSET;
    const auto f = slide({.codebook = true,
                          .edit = [&model_at, &streams_at](std::vector<b::CipherEntry>& e, const Blocks& blocks) {
                              e[0].ONNX_MODEL_OFFSET = model_at = blocks.codebook;
                              e[0].STREAM_OFFSETS_OFFSET = streams_at = blocks.tables;
                          }});
    const ::Iris::File::Parser parser(::Iris::File::FileAccessInfo{f.data(), f.size()});
    std::optional<::Iris::File::CipherEntryView> entry = ::Iris::File::CipherEntryView{.firstLayer = 7};
    const auto read = parser.cipher_entry(0, entry);
    const bool entry_named = read.code_as<::Iris::File::FileError>() == ::Iris::File::FileError::CONFORMANCE &&
                             read.message.find("ONNX model at " + std::to_string(model_at) + " does not validate: ") !=
                                 std::string::npos;
    if (!entry_named) std::fprintf(stderr, "  cipher_entry: %s\n", read.message.c_str());
    IFE_CHECK(entry_named);
    IFE_CHECK(entry && entry->firstLayer == 7);   // written only on success
    std::array<std::span<const BYTE>, 4> lanes{};
    std::uint8_t count = 9;
    const auto sliced = parser.cipher_lanes(0, 0, lanes, count);
    const bool lanes_named = sliced.code_as<::Iris::File::FileError>() == ::Iris::File::FileError::CONFORMANCE &&
                             sliced.message.find("the cipher stream offsets at " + std::to_string(streams_at) +
                                                 " does not validate: ") != std::string::npos;
    if (!lanes_named) std::fprintf(stderr, "  cipher_lanes: %s\n", sliced.message.c_str());
    IFE_CHECK(lanes_named);
    IFE_CHECK(count == 9);   // written only on success
}

// RTM Cipher_02
/// A row count whose frequencies need 2^32 bytes: twice it passes a 32-bit `size_t`, the size the wasm32 build has.
constexpr std::uint32_t SYMBOLS_PAST_A_32_BIT_SIZE = 0x80000000;

void test_a_row_whose_length_passes_a_32_bit_size_is_refused() {
    // R-10.20.21 (RTM Cipher_02): the lens measures a row in 64 bits, so a symbol
    // count whose frequencies would wrap a 32-bit size is PAYLOAD_OVERRUN on every
    // host, and no accessor reads past the payload.
    std::array<BYTE, sizeof(std::uint32_t)> counts{};   // one row's u32 symbol count, and no frequencies
    ::Iris::File::store<std::uint32_t>(counts.data(), SYMBOLS_PAST_A_32_BIT_SIZE);
    const ::Iris::File::CipherEntryView::EntropyTables tables{.precision = 16, .rowCount = 1, .payload = counts};
    using ::Iris::File::FileError;
    std::span<const BYTE> row{&UNTOUCHED_BYTE, 1};
    std::uint32_t symbols = UNTOUCHED_COUNT;
    std::uint16_t frequency = UNTOUCHED_FREQUENCY;
    const ::Iris::Result row0 = tables.row(0, row);
    const ::Iris::Result symbols0 = tables.symbols(0, symbols);
    IFE_CHECK(row0.code_as<FileError>() == FileError::PAYLOAD_OVERRUN && row.data() == &UNTOUCHED_BYTE);
    IFE_CHECK(symbols0.code_as<FileError>() == FileError::PAYLOAD_OVERRUN && symbols == UNTOUCHED_COUNT);
    // Last, since a lens that let the row through would read past the payload here.
    const ::Iris::Result last = tables.frequency(0, SYMBOLS_PAST_A_32_BIT_SIZE - 1, frequency);
    IFE_CHECK(last.code_as<FileError>() == FileError::PAYLOAD_OVERRUN && frequency == UNTOUCHED_FREQUENCY);
}

void test_a_row_whose_symbol_count_lies_past_the_payload_is_refused_naming_it() {
    // R-10.20.21 (RTM Cipher_02): three rows declared over a payload holding the
    // first row's count alone, so the second and third counts lie past it:
    // PAYLOAD_OVERRUN naming the row, and the output untouched.
    std::array<BYTE, sizeof(std::uint32_t)> counts{};   // row 0's u32 symbol count, and nothing after it
    ::Iris::File::store<std::uint32_t>(counts.data(), 1);
    const ::Iris::File::CipherEntryView::EntropyTables tables{.precision = 16, .rowCount = 3, .payload = counts};
    using ::Iris::File::FileError;
    std::uint32_t symbols = UNTOUCHED_COUNT;
    std::span<const BYTE> row{&UNTOUCHED_BYTE, 1};
    const ::Iris::Result symbols1 = tables.symbols(1, symbols);
    const ::Iris::Result row2 = tables.row(2, row);
    IFE_CHECK(symbols1.code_as<FileError>() == FileError::PAYLOAD_OVERRUN &&
              symbols1.message.find("row 1's symbol count") != std::string::npos && symbols == UNTOUCHED_COUNT);
    IFE_CHECK(row2.code_as<FileError>() == FileError::PAYLOAD_OVERRUN && row.data() == &UNTOUCHED_BYTE);
}

}  // namespace

int main() {
    test_level_1_no_cipher_validates();
    test_level_2_a_model_alone_validates();
    test_level_3_codebook_with_every_tile_omitted_validates();
    test_codebook_with_a_tile_stream_validates();
    test_two_entries_on_their_own_layers_validate();
    test_an_entry_naming_no_block_is_refused();
    test_a_codebook_without_a_model_is_refused();
    test_tables_without_a_codebook_validate();
    test_a_vq_stream_without_a_codebook_is_refused();
    test_stream_offsets_without_tables_are_refused();
    test_a_slot_naming_another_kind_of_block_is_refused();
    test_last_layer_past_the_pyramid_is_refused();
    test_first_layer_after_the_last_is_refused();
    test_two_entries_serving_one_layer_are_refused();
    test_codebook_count_other_than_k_by_d_is_refused();
    test_frequencies_short_of_the_precision_are_refused();
    test_a_zero_frequency_is_refused();
    test_tables_whose_symbols_are_not_the_codebooks_k_are_refused();
    test_rows_of_different_lengths_validate();
    test_a_row_of_one_symbol_is_refused();
    test_tables_count_other_than_their_rows_is_refused();
    test_rows_past_the_symbol_counts_written_are_refused();
    test_a_codebook_whose_d_is_not_the_contracts_48_is_refused();
    test_a_tile_length_not_a_multiple_of_4_validates_without_a_cipher();
    test_a_tile_length_not_a_multiple_of_4_is_refused_under_the_rgb_contract();
    test_stream_offsets_count_other_than_the_entrys_tiles_is_refused();
    test_a_stream_format_no_version_defines_is_refused();
    test_stream_size_disagreeing_with_its_lanes_is_refused();
    test_stream_with_no_lanes_is_refused();
    test_a_stream_starting_inside_the_file_header_is_refused();
    test_a_lane_shorter_than_a_coder_state_is_framed_and_left_to_its_decoder();
    test_a_lane_with_a_partial_refill_is_framed_and_left_to_its_decoder();
    test_a_codebook_whose_entry_0_is_not_zero_is_refused();
    test_an_fp16_codebook_with_a_multiplier_other_than_1_is_refused();
    test_a_lane_whose_state_starts_below_the_coders_bound_is_framed_and_left_to_its_decoder();
    test_a_cipher_appended_in_place_validates();
    test_a_model_alone_appends_with_no_streams();
    test_a_builder_on_a_callers_memory_leaves_the_header_to_it();
    test_append_cipher_refuses_malformed_input_and_claims_nothing();
    test_append_cipher_returns_the_failure_with_its_code();
    test_the_builder_frames_lanes_whatever_their_coder_state();
    test_the_parser_hands_out_each_lane();
    test_two_entries_each_serve_their_own_layers();
    test_a_slide_without_a_cipher_has_no_lanes();
    test_the_parser_reads_the_entry_serving_a_layer();
    test_a_model_alone_reads_with_its_other_slots_empty();
    test_the_parser_reads_each_row_at_its_own_length();
    test_a_layer_no_entry_serves_reads_as_none();
    test_a_slide_without_a_cipher_has_no_entry();
    test_a_codebook_breaking_its_layout_is_not_read();
    test_a_newer_files_stream_format_is_left_to_its_decoder();
    test_lanes_of_a_stream_format_this_build_cannot_slice_are_refused_naming_it();
    test_a_1_0_cipher_is_reserved_and_names_no_entry();
    test_a_1_0_file_carrying_the_reserved_header_alone_is_refused();
    test_a_slot_naming_a_block_of_another_kind_is_refused_naming_it();
    test_a_row_whose_length_passes_a_32_bit_size_is_refused();
    test_a_row_whose_symbol_count_lies_past_the_payload_is_refused_naming_it();
    if (g_failures == 0) std::printf("ife_cipher_tests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
