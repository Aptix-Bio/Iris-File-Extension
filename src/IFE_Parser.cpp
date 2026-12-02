/**
 * @file IFE_Parser.cpp
 * @brief Implementation of the read handle/body declared in "IFE_Parser.hpp"
 *        and "IrisFileExtension.hpp".
 * @copyright Iris Developers, 2025-2026
 */

#include "IFE_Parser.hpp"
#include "IFE_Failure.hpp"      // Failure, boundary
#include "IFE_Primitives.hpp"   // tile_frame_error
#include "IFE_CipherStreams.hpp" // the one slicing of a VQ index stream
#include "IrisMemory.hpp"       // priv: Iris::Memory, for create_parser

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace Iris::File {

namespace k = ::Iris::File::constants;
namespace b = ::Iris::File::blocks;

namespace {

/// The lifted structure, or the lift's failure thrown on to the caller's
/// boundary with its code and place.
const Abstraction::File& lifted(const Parser_t& parser) {
    const Abstraction::File* file = nullptr;
    const Result result = parser.abstraction(file);
    if (result.failed()) throw Failure(result);
    return *file;
}

/// NO_SUCH_TILE, naming the layer, unless the slide has @p layer.
void require_layer(const Abstraction::File& file, uint32_t layer) {
    if (layer >= file.tileTable.layers.size())
        throw Failure(FileError::NO_SUCH_TILE, "IFE Parser: layer " + std::to_string(layer) +
                      " of a slide with " + std::to_string(file.tileTable.layers.size()) + " layers");
}

/// The entry for (layer, tile), or NO_SUCH_TILE naming what was asked for.
const Abstraction::TileEntry& entry_at(const Abstraction::File& file, uint32_t layer, uint32_t tile) {
    require_layer(file, layer);
    const auto& layers = file.tileTable.layers;
    if (tile >= layers[layer].size())
        throw Failure(FileError::NO_SUCH_TILE, "IFE Parser: tile " + std::to_string(tile) + " of layer " +
                      std::to_string(layer) + ", which has " +
                      std::to_string(layers[layer].size()) + " tiles");
    return layers[layer][tile];
}

/// A span over [offset, offset + size), or OUT_OF_BOUNDS if it leaves the
/// file. The abstraction has already checked every range it hands out; this
/// is the last line, so a span can never point past the mapping.
std::span<const BYTE> span_at(const FileAccessInfo& info, Offset offset, Size size, const std::string& what) {
    // Never `offset + size <= file_size`: that sum can wrap.
    if (offset > info.file_size || info.file_size - offset < size)
        throw Failure(FileError::OUT_OF_BOUNDS, "IFE Parser: " + what + " (OFFSET " + std::to_string(offset) +
                      ", SIZE " + std::to_string(size) + ") lies outside the " +
                      std::to_string(info.file_size) + "-byte file");
    return {info.file_ptr + offset, static_cast<std::size_t>(size)};
}

/// The cipher entry serving @p layer, or std::nullopt when the slide has no
/// cipher or no entry serves the layer; the first that serves it answers, as
/// the validator lets only one. CIPHER and its entries are optional slots:
/// NULL_OFFSET is none, and anything else must be the block it claims before
/// a field of it is read, so a damaged one is refused rather than read past
/// or taken for absent.
/// Preconditions: the slide lifted, so its header and tile table validated.
std::optional<b::CIPHER_ENTRIES::CIPHER_ENTRY> serving_entry(const FileAccessInfo& info, uint32_t layer) {
    const b::FILE_HEADER header = versioned_root(info.file_ptr, info.file_size);
    const b::CIPHER      cipher = header.tile_table_offset().cipher_offset();
    if (cipher.__offset == k::NULL_OFFSET) return std::nullopt;
    if (!cipher)
        throw Failure(FileError::CONFORMANCE, "IFE Parser: the codec cipher at " +
                                                  std::to_string(cipher.__offset) + " does not validate");
    const b::CIPHER_ENTRIES entries = cipher.entries_offset();
    if (entries.__offset == k::NULL_OFFSET) return std::nullopt;   // a 1.0 cipher: reserved, no entries
    if (!entries) throw Failure(FileError::CONFORMANCE, "IFE Parser: the cipher entries array does not validate");
    for (uint32_t i = 0; i < entries.count(); ++i) {
        const auto e = entries.entry(i);
        if (layer >= e.first_layer().value_or(0) && layer <= e.last_layer().value_or(0)) return e;
    }
    return std::nullopt;
}

/// Whether an entry's slot names @p block: false for NULL_OFFSET, and
/// CONFORMANCE, naming the slot, for a block that does not validate.
template <class Block>
bool names(const Block& block, const std::string& entry, const char* slot) {
    if (block.__offset == k::NULL_OFFSET) return false;
    if (!block)
        throw Failure(FileError::CONFORMANCE, "IFE Parser: " + entry + "'s " + slot + " at " +
                                                  std::to_string(block.__offset) + " does not validate");
    return true;
}

std::span<const BYTE> span_of(const ByteSpan& run) {
    return {run.data, static_cast<std::size_t>(run.size)};
}

}  // namespace

// =====================================================================
// Parser_t — the body
// =====================================================================

Result Parser_t::abstraction(const Abstraction::File*& file) const noexcept
{
    return boundary("Parser::abstraction", [&] {
        // A throw leaves the flag unset, so a damaged file refuses on every
        // call rather than handing back a half-lifted structure.
        std::call_once(m_lifted, [this] {
            Abstraction::File lift;
            const Result result = ::Iris::File::abstract_file_structure(m_info, lift);
            if (result.failed()) throw Failure(result);
            m_abstraction = std::move(lift);
        });
        file = &m_abstraction;
    });
}

Result Parser_t::tile(uint32_t layer, uint32_t tile, std::span<const BYTE>& stream) const noexcept
{
    return boundary("Parser::tile", [&] {
        const Abstraction::TileEntry& entry = entry_at(lifted(*this), layer, tile);
        stream = entry.offset == k::NULL_TILE   // no tile at this grid position
            ? std::span<const BYTE>{}
            : span_at(m_info, entry.offset, entry.size,
                      "layer " + std::to_string(layer) + ", tile " + std::to_string(tile));
    });
}

// RTM Cipher_02
Result Parser_t::cipher_lanes(uint32_t layer, uint32_t tile, std::span<std::span<const BYTE>> lanes,
                              uint8_t& count) const noexcept
{
    return boundary("Parser::cipher_lanes", [&] {
        const Abstraction::File& file = lifted(*this);
        entry_at(file, layer, tile);   // NO_SUCH_TILE for a grid position the slide does not have
        const std::string what = "layer " + std::to_string(layer) + ", tile " + std::to_string(tile);

        // The entry serving this layer, and the stream offsets in its slot. A
        // tile's place among its entry's tiles counts from FIRST_LAYER's first.
        const auto served = serving_entry(m_info, layer);
        const b::CIPHER_STREAM_OFFSETS streams = served ? served->stream_offsets_offset() : b::CIPHER_STREAM_OFFSETS{};
        uint64_t index = tile;
        if (served)
            for (uint32_t l = served->first_layer().value_or(0); l < layer; ++l)
                index += file.tileTable.layers[l].size();
        if (streams.__offset == k::NULL_OFFSET) {   // no cipher, no entry, or a model alone: no lanes
            count = 0;
            return;
        }
        if (const b::Status s = streams.validate(); !s)
            throw Failure(FileError::CONFORMANCE, "IFE Parser: the cipher stream offsets at " +
                                                      std::to_string(streams.__offset) + " do not validate");
        if (streams.stream() != k::CipherStreams::CIPHER_STREAM_VQ_INDICES)
            throw Failure(FileError::CONFORMANCE, "IFE Parser: " + what + "'s cipher stream is not a VQ "
                                                      "index stream, so it has no lanes to slice");
        if (index >= streams.count())
            throw Failure(FileError::BAD_TILE_ENTRY, "IFE Parser: the cipher stream offsets hold " +
                                                         std::to_string(streams.count()) + " entries, none for " + what);
        const auto     entry  = streams.entry(static_cast<uint32_t>(index));
        const uint64_t offset = entry.offset().value_or(k::NULL_TILE);
        if (offset == k::NULL_TILE) {   // omitted: every cell is codebook entry 0
            count = 0;
            return;
        }
        const std::span<const BYTE> stream = span_at(m_info, offset, entry.size_field().value_or(0),
                                                     what + "'s cipher stream");
        // The room check precedes the slicing, so a refusal writes no output.
        if (!stream.empty() && stream[0] > lanes.size())
            throw Failure(FileError::OUTPUT_TOO_SMALL, "IFE Parser: " + what + "'s cipher stream holds " +
                                                           std::to_string(stream[0]) + " lanes, more than the " +
                                                           std::to_string(lanes.size()) + " the caller made room for");
        uint8_t sliced = 0;
        if (const std::string why = cipher_streams::slice_vq_lanes(stream, lanes, sliced); !why.empty())
            throw Failure(FileError::CONFORMANCE, "IFE Parser: " + what + "'s cipher stream " + why);
        count = sliced;
    });
}

// RTM Cipher_02 (R-10.20.16)
Result Parser_t::cipher_entry(uint32_t layer, std::optional<CipherEntryView>& entry) const noexcept
{
    return boundary("Parser::cipher_entry", [&] {
        require_layer(lifted(*this), layer);
        const auto served = serving_entry(m_info, layer);
        if (!served) {   // no cipher, or no entry serves this layer
            entry.reset();
            return;
        }
        const std::string name = "the cipher entry serving layer " + std::to_string(layer);
        CipherEntryView view{.firstLayer = served->first_layer().value_or(0),
                             .lastLayer  = served->last_layer().value_or(0)};
        if (const b::CIPHER_ONNX_MODEL model = served->onnx_model_offset(); names(model, name, "ONNX model"))
            view.model = CipherEntryView::Model{
                .contract = model.contract().value_or(k::ModelContracts::MODEL_CONTRACT_UNDEFINED),
                .bytes    = span_of(model.bytes())};
        // A codebook and tables are checked as the validator checks them, so
        // each span handed out holds exactly what K x D or its rows describe.
        if (const b::CIPHER_CODEBOOK book = served->codebook_offset(); names(book, name, "codebook")) {
            if (const std::string why = cipher_streams::codebook_error(book, name); !why.empty())
                throw Failure(FileError::CONFORMANCE, "IFE Parser: " + why);
            view.codebook = CipherEntryView::Codebook{
                .k      = book.k().value_or(0),
                .d      = book.d().value_or(0),
                .role   = book.role().value_or(k::CodebookRoles::CODEBOOK_ROLE_UNDEFINED),
                .dtype  = book.dtype().value_or(k::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED),
                .scale  = book.scale().value_or(0.0f),
                .values = span_of(book.bytes())};
        }
        if (const b::CIPHER_ENTROPY_TABLES tables = served->entropy_tables_offset();
            names(tables, name, "entropy tables")) {
            CipherEntryView::EntropyTables read{.precision = tables.precision().value_or(0),
                                                .rows      = std::vector<std::span<const BYTE>>(tables.rows().value_or(0))};
            const std::string why = cipher_streams::entropy_tables_error(tables, name, read.rows);
            if (!why.empty()) throw Failure(FileError::CONFORMANCE, "IFE Parser: " + why);
            view.entropyTables = std::move(read);
        }
        if (const b::CIPHER_STREAM_OFFSETS streams = served->stream_offsets_offset();
            names(streams, name, "stream offsets"))
            view.streams = streams.stream().value_or(k::CipherStreams::CIPHER_STREAM_UNDEFINED);
        entry = std::move(view);
    });
}

Result Parser_t::tile_planes(uint32_t layer, uint32_t tile, uint16_t& planes) const noexcept
{
    return boundary("Parser::tile_planes", [&] {
        const Abstraction::File&      file  = lifted(*this);
        const Abstraction::TileEntry& entry = entry_at(file, layer, tile);
        if (entry.offset == k::NULL_TILE) {
            planes = 0;
            return;
        }
        const uint16_t layer_planes = file.tileTable.planes[layer];   // normalised: at least 1
        if (layer_planes <= 1) {
            planes = 1;
            return;
        }

        // Every stream of a Z-stacked layer is framed, and abstraction() has
        // already refused a file where one is not; checked again because this
        // is the read that depends on it.
        const b::FILE_HEADER header = versioned_root(m_info.file_ptr, m_info.file_size);
        // Global indices ascend by layer, row-major within a layer.
        uint64_t global = tile;
        for (uint32_t l = 0; l < layer; ++l) global += file.tileTable.layers[l].size();
        if (const char* why = tile_frame_error(m_info.file_ptr, m_info.file_size, header.__version,
                                               entry.offset, global, layer_planes))
            throw Failure(FileError::BAD_TILE_ENTRY, "IFE Parser: layer " + std::to_string(layer) +
                          ", tile " + std::to_string(tile) + " " + why);
        const b::TILE_PIXEL_DATA frame{m_info.file_ptr, entry.offset, m_info.file_size, header.__version};
        planes = std::max<uint16_t>(frame.z_planes().value_or(0), 1);   // zero means one plane
    });
}

Result Parser_t::image(const std::string& label, std::span<const BYTE>& stream) const noexcept
{
    return boundary("Parser::image", [&] {
        const Abstraction::File& file  = lifted(*this);
        const auto               found = file.images.find(label);
        if (found == file.images.end())
            throw Failure(FileError::NO_SUCH_IMAGE, "IFE Parser: no associated image labelled '" + label + "'");
        stream = span_at(m_info, found->second.offset, found->second.byteSize,
                         "associated image '" + label + "'");
    });
}

// =====================================================================
// Parser — the handle
// =====================================================================

Parser::Parser(const FileAccessInfo& info)
    : Base(std::make_shared<Parser_t>(info)) {}

Result create_parser(const ParserDesc& desc, Parser& parser) noexcept
{
    return boundary("create_parser", [&] {
        auto memory = std::make_shared<Iris::Memory>();
        const Iris::Result made = Iris::create_memory(
            Iris::MemoryCreateInfo{.filepath = desc.filepath, .read_only = true}, *memory);
        if (made.failed())
            throw Failure(FileError::NOT_MAPPED, "IFE Parser: could not open " + desc.filepath.string() + " (" +
                          made.message + ")");
        // A read-only arena's capacity is the file's own size.
        const FileAccessInfo info{memory->base(), memory->capacity()};
        parser = Parser(std::make_shared<Parser_t>(info, std::shared_ptr<const void>(std::move(memory))));
    });
}

Result Parser::is_iris_slide_file() const noexcept { return get()->is_iris_slide_file(); }
Result Parser::validate_file_structure() const noexcept { return get()->validate_file_structure(); }
Result Parser::abstract_file_structure(Abstraction::File& file) const noexcept {
    return get()->abstract_file_structure(file);
}
Result Parser::abstraction(const Abstraction::File*& file) const noexcept { return get()->abstraction(file); }
Result Parser::tile(uint32_t layer, uint32_t tile, std::span<const BYTE>& stream) const noexcept {
    return get()->tile(layer, tile, stream);
}
Result Parser::cipher_lanes(uint32_t layer, uint32_t tile, std::span<std::span<const BYTE>> lanes,
                            uint8_t& count) const noexcept {
    return get()->cipher_lanes(layer, tile, lanes, count);
}
Result Parser::cipher_entry(uint32_t layer, std::optional<CipherEntryView>& entry) const noexcept {
    return get()->cipher_entry(layer, entry);
}
Result Parser::tile_planes(uint32_t layer, uint32_t tile, uint16_t& planes) const noexcept {
    return get()->tile_planes(layer, tile, planes);
}
Result Parser::image(const std::string& label, std::span<const BYTE>& stream) const noexcept {
    return get()->image(label, stream);
}
const FileAccessInfo& Parser::info() const noexcept { return get()->info(); }
const BYTE*           Parser::data() const noexcept { return get()->data(); }
Size                  Parser::size() const noexcept { return get()->size(); }

}  // namespace Iris::File
