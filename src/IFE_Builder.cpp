/**
 * @file IFE_Builder.cpp
 * @brief Implementation of the write handle/body declared in "IFE_Builder.hpp"
 *        and "IrisFileExtension.hpp".
 * @copyright Iris Developers, 2025-2026
 */

#include "IFE_Builder.hpp"
#include "IFE_Parser.hpp"       // Parser_t, for Builder_t::query()
#include "IFE_CipherStreams.hpp" // the stream framing, for append_cipher's streams
#include "IFE_Failure.hpp"      // Failure, boundary: append_cipher's Result

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

namespace Iris::File {

namespace k = ::Iris::File::constants;
namespace b = ::Iris::File::blocks;

namespace {

/// The coordinate every tile error names.
std::string where(std::uint32_t __layer, std::uint32_t __tile) {
    return "IFE Builder: layer " + std::to_string(__layer) + ", tile " + std::to_string(__tile);
}

}  // namespace

// =====================================================================
// Builder_t — the body
// =====================================================================

Builder_t::Builder_t(const Iris::Memory& memory, const BuilderCreateInfo& info)
    : m_memory(memory),
      m_path(info.filepath),
      m_tile_frames(info.tile_frames),
      m_summary(info.summary && info.memory == nullptr),
      m_base(reinterpret_cast<::Iris::File::BYTE*>(memory.base()))
{
    // A builder writes into the mapping, so an empty one is a caller error,
    // not a stream to seal later.
    if (m_base == nullptr || m_memory.capacity() == 0)
        throw std::runtime_error("IFE Builder: the arena holds no writable mapping");
    // RTM Write_05
    // The head starts past the FILE_HEADER (see m_head), and past the
    // FILE_SUMMARY reserved after it, so the arena must at least hold what
    // finalize writes there. The summary has a fixed size, so it is reserved
    // before the first claim and filled once the blocks it lists are placed
    // (SB-1.3, D32): a reader's first range request then holds both.
    const ::Iris::File::Size reserved =
        b::FILE_HEADER::header_size + (m_summary ? b::FILE_SUMMARY::header_size : 0);
    if (m_memory.capacity() < reserved)
        throw std::runtime_error(
            "IFE Builder: arena capacity (" + std::to_string(m_memory.capacity()) +
            " bytes) cannot hold the " + std::to_string(reserved) +
            "-byte FILE_HEADER and its reserved FILE_SUMMARY");
    // The reserved region is never claimed (the head starts past it), so it is
    // committed here: `finalize` writes it, and a Windows anonymous arena
    // faults on a page nobody committed (Iris::Memory::commit).
    m_memory.commit(0, reserved);
    m_head.store(reserved, std::memory_order_release);
    // On the caller's arena the head starts where the caller says, past bytes
    // that are the caller's (RTM Cipher_02: the cipher appended in place).
    if (info.memory) {
        if (info.head < b::FILE_HEADER::header_size || info.head > m_memory.capacity())
            throw std::invalid_argument("IFE Builder: a head at " + std::to_string(info.head) +
                                        " lies inside the " + std::to_string(b::FILE_HEADER::header_size) +
                                        "-byte file header or past the caller's " +
                                        std::to_string(m_memory.capacity()) + "-byte arena");
        m_head.store(info.head, std::memory_order_release);
        m_callers_arena = true;
    }
}

void Builder_t::ensure_open(const char* what) const
{
    if (m_finalized.load(std::memory_order_acquire))
        throw std::logic_error(std::string("IFE Builder: ") + what +
                               " after finalize; the builder accepts no more writes");
}

::Iris::File::Offset Builder_t::claim(::Iris::File::Size bytes)
{
    // Lock-free bump: load, bounds-check, CAS. A losing CAS re-reads and
    // retries, so concurrent callers each win a distinct whole range. The
    // bounds test precedes the CAS, so a claim that cannot fit never publishes
    // a head past capacity -- it throws instead, and the throw is the abort.
    ensure_open("claim");
    const ::Iris::File::Size cap = m_memory.capacity();
    ::Iris::File::Offset current = m_head.load(std::memory_order_relaxed);
    for (;;)
    {
        // Overflow-safe: `current > cap` first, so `cap - current` cannot wrap.
        // A Failure is a std::runtime_error, so the throwing Builder calls
        // keep their type until R-9, and append_cipher's boundary its code.
        if (current > cap || bytes > cap - current)
            throw Failure(FileError::ARENA_EXHAUSTED,
                "IFE Builder: arena capacity (" + std::to_string(cap) +
                " bytes) exhausted at head " + std::to_string(current) +
                " while claiming " + std::to_string(bytes) +
                "; reserve a larger BuilderCreateInfo::capacity");
        if (m_head.compare_exchange_weak(current, current + bytes,
                                         std::memory_order_acq_rel,
                                         std::memory_order_relaxed)) {
            // The range is ours; make it touchable before anyone writes it. A
            // no-op except on a Windows anonymous arena, which is reserved,
            // not committed (Iris::Memory::commit).
            m_memory.commit(current, bytes);
            return current;
        }
    }
}

// ---- the tile table ------------------------------------------------------ //

void Builder_t::set_tile_table(const BuilderTileTableInfo& info)
{
    ensure_open("set_tile_table");
    std::lock_guard<std::mutex> lock(m_table_mutex);
    if (m_table_ready.load(std::memory_order_acquire))
        throw std::logic_error("IFE Builder: set_tile_table called twice");

    const auto& layers = info.extent.layers;
    if (layers.empty())
        throw std::invalid_argument("IFE Builder: the tile table declares no layers");
    if (!info.planes.empty() && info.planes.size() != layers.size())
        throw std::invalid_argument(
            "IFE Builder: planes has " + std::to_string(info.planes.size()) +
            " entries for " + std::to_string(layers.size()) + " layers");

    // Global tile indices ascend by layer, row-major within a layer: the
    // first index of layer l is the number of tiles all preceding layers hold.
    std::vector<std::uint64_t> first(layers.size() + 1, 0);
    for (std::size_t l = 0; l < layers.size(); ++l)
        first[l + 1] = first[l] + static_cast<std::uint64_t>(layers[l].xTiles) * layers[l].yTiles;
    // The TILE_OFFSETS COUNT and a frame's TILE_INDEX are both u32.
    if (first.back() > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument(
            "IFE Builder: " + std::to_string(first.back()) +
            " tiles exceed what a u32 global tile index can address");

    m_layer_planes = info.planes;
    if (m_layer_planes.empty()) m_layer_planes.assign(layers.size(), 0);   // 0 = single plane
    m_layer_first = std::move(first);
    m_slots       = std::make_unique<TileSlot[]>(m_layer_first.back());
    m_table_ready.store(true, std::memory_order_release);
}

std::uint64_t Builder_t::global_index(std::uint32_t layer, std::uint32_t tile) const
{
    if (!m_table_ready.load(std::memory_order_acquire))
        throw std::logic_error("IFE Builder: append a tile only after set_tile_table");
    if (static_cast<std::size_t>(layer) + 1 >= m_layer_first.size())
        throw std::out_of_range(where(layer, tile) + ": the slide has " +
                                std::to_string(m_layer_first.size() - 1) + " layers");
    const std::uint64_t count = m_layer_first[layer + 1] - m_layer_first[layer];
    if (tile >= count)
        throw std::out_of_range(where(layer, tile) + ": the layer has " +
                                std::to_string(count) + " tiles");
    return m_layer_first[layer] + tile;
}

Offset Builder_t::append_tile(std::uint32_t layer, std::uint32_t tile, const BYTE* data,
                              Size size, std::uint16_t z_planes)
{
    ensure_open("append_tile");
    const std::uint64_t global = global_index(layer, tile);
    TileSlot& s = m_slots[global];

    if (data == nullptr || size == 0)
        throw std::invalid_argument(where(layer, tile) +
                                    ": an empty stream (append_null_tile records no tile)");
    // SIZE is u24 on the wire: a larger stream would be silently truncated.
    if (size > 0xFFFFFF)
        throw std::invalid_argument(where(layer, tile) + ": a " + std::to_string(size) +
                                    "-byte stream; a tile stream is at most 16777215 bytes");

    // A Z-stacked layer frames every stream, because the frame is the only
    // place the format records how many planes a stream carries; a stream
    // may carry fewer than the layer's maximum, never more.
    const std::uint16_t layer_planes = m_layer_planes[layer];
    const bool          z_stacked    = layer_planes > 1;
    const std::uint16_t max_planes   = z_stacked ? layer_planes : 1;
    if (z_planes > max_planes)
        throw std::invalid_argument(where(layer, tile) + ": " + std::to_string(z_planes) +
                                    " planes in a layer of at most " + std::to_string(max_planes));

    // Cheap early refusal; the CAS below is the authority.
    if (s.offset.load(std::memory_order_acquire) != UNWRITTEN)
        throw std::logic_error(where(layer, tile) + ": already appended");

    // The frame, when there is one, sits immediately before the stream, so one
    // claim covers both and the anchor is the first byte past the frame.
    const bool   framed = z_stacked || m_tile_frames;
    const Size   frame  = framed ? b::TILE_PIXEL_DATA::header_size : 0;
    const Offset anchor = claim(frame + size) + frame;
    // OFFSET is u40, and its maximum is NULL_TILE. Checked before any byte is
    // written, so a refused tile leaves no frame naming a stream that is not there.
    if (anchor > k::NULL_TILE - size)
        throw std::runtime_error(where(layer, tile) + ": the stream at " + std::to_string(anchor) +
                                 " lies past the 40-bit tile offset range");

    if (framed) {
        // store() takes the ANCHOR — the stream's first byte, the one the tile
        // offsets entry names — and lays the frame out backward from it
        // (DESIGN_NOTES.md, "TILE_PIXEL_DATA grows backwards"). Passing the frame's
        // start would write a self-consistent frame five bytes early, attached
        // to nothing.
        const b::Status status = b::store(m_base, anchor, b::TilePixelDataCreateInfo{
            .TILE_INDEX = static_cast<std::uint32_t>(global),
            .Z_PLANES   = z_planes});
        if (!status)
            throw std::runtime_error(where(layer, tile) + ": the tile frame failed to store (field '" +
                                     std::string(status.field) + "')");
    }
    std::memcpy(m_base + anchor, data, size);

    std::uint64_t expected = UNWRITTEN;
    if (!s.offset.compare_exchange_strong(expected, anchor, std::memory_order_acq_rel,
                                          std::memory_order_acquire))
        throw std::logic_error(where(layer, tile) + ": already appended");
    s.size = static_cast<std::uint32_t>(size);
    return anchor;
}

void Builder_t::append_null_tile(std::uint32_t layer, std::uint32_t tile)
{
    ensure_open("append_null_tile");
    TileSlot& s = m_slots[global_index(layer, tile)];
    std::uint64_t expected = UNWRITTEN;
    if (!s.offset.compare_exchange_strong(expected, k::NULL_TILE, std::memory_order_acq_rel,
                                          std::memory_order_acquire))
        throw std::logic_error(where(layer, tile) + ": already appended");
    s.size = 0;
}

// ---- associated images --------------------------------------------------- //

Offset Builder_t::append_image(const AssociatedImageInfo& info, const BYTE* data, Size size)
{
    ensure_open("append_image");
    const std::string& label = info.imageLabel;
    const std::string  what  = "IFE Builder: image '" + label + "'";
    refuse_retired(what, static_cast<k::ImageEncodings>(info.encoding));
    if (data == nullptr || size == 0)
        throw std::invalid_argument(what + ": an empty image stream");
    // TITLE_SIZE is u16 and IMAGE_SIZE u32 on the wire.
    if (label.size() > 0xFFFF)
        throw std::invalid_argument(what + ": the label exceeds 65535 bytes");
    if (size > 0xFFFFFFFF)
        throw std::invalid_argument(what + ": the stream exceeds 4294967295 bytes");
    {
        // The read side keys images by label, so a second one would be lost.
        std::lock_guard<std::mutex> lock(m_images_mutex);
        if (!m_image_labels.insert(label).second)
            throw std::invalid_argument(what + ": appended twice");
    }

    // The generated size_of covers the IMAGE_BYTES header only; the label and
    // the stream follow it, so the claim adds both.
    const Offset at = claim(b::IMAGE_BYTES::header_size + label.size() + size);
    const b::Status status = b::store(m_base, at, b::ImageBytesCreateInfo{
        .TITLE_SIZE = static_cast<std::uint16_t>(label.size()),
        .IMAGE_SIZE = static_cast<std::uint32_t>(size)});
    if (!status)
        throw std::runtime_error(what + ": IMAGE_BYTES failed to store (field '" +
                                 std::string(status.field) + "')");
    BYTE* const payload = m_base + at + b::IMAGE_BYTES::header_size;
    std::memcpy(payload, label.data(), label.size());
    std::memcpy(payload + label.size(), data, size);

    std::lock_guard<std::mutex> lock(m_images_mutex);
    m_images.push_back(b::ImageEntry{
        .BYTES_OFFSET = at,
        .WIDTH        = info.width,
        .HEIGHT       = info.height,
        .ENCODING     = static_cast<k::ImageEncodings>(info.encoding),
        .FORMAT       = static_cast<k::PixelFormats>(info.sourceFormat),
        // The codec vocabulary holds orientation as binary16 bits; the entry
        // takes degrees, and store() encodes them back to the same bits.
        .ORIENTATION  = half_to_float(static_cast<std::uint16_t>(info.orientation))});
    return at;
}

// ---- the clinical stream ------------------------------------------------ //

Offset Builder_t::append_clinical(k::ClinicalEncodings encoding, const BYTE* data, Size size)
{
    ensure_open("append_clinical");
    const std::string what = "IFE Builder: clinical stream";
    // A decoder selects its parser from ENCODING (spec ife-clinical-metadata),
    // so a value that names no serialization is refused before anything is
    // claimed.
    const std::string_view name = k::member_name(encoding);
    if (name.empty())
        throw std::invalid_argument(what + ": encoding " +
                                    std::to_string(static_cast<unsigned>(encoding)) +
                                    " is not a clinical_encodings member");
    if (encoding == k::ClinicalEncodings::CLINICAL_UNDEFINED)
        throw std::invalid_argument(what + ": CLINICAL_UNDEFINED names no serialization");
    refuse_retired(what, encoding);
    if (data == nullptr || size == 0)
        throw std::invalid_argument(what + ": " + std::string(name) + " with an empty stream");
    // COUNT is u32 on the wire.
    if (size > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument(what + ": a " + std::to_string(size) +
                                    "-byte stream exceeds the u32 COUNT");
    const Offset metadata = m_metadata.load(std::memory_order_acquire);
    if (metadata != k::NULL_OFFSET)
        throw std::logic_error(what + ": METADATA was written at offset " +
                               std::to_string(metadata) +
                               " before it; append the stream first, since METADATA names it");

    // One stream per file: METADATA has a single CLINICAL_OFFSET. The CAS
    // reserves the slot before the claim, so a refused second stream takes
    // no space.
    Offset first = k::NULL_OFFSET;
    if (!m_clinical.compare_exchange_strong(first, APPENDING, std::memory_order_acq_rel,
                                            std::memory_order_acquire))
        throw std::logic_error(what + ": " + std::string(name) +
                               " refused; the file's one clinical stream " +
                               (first == APPENDING ? std::string("is being appended")
                                                   : "is at offset " + std::to_string(first)));

    const b::ClinicalMetadataCreateInfo info{.ENCODING = encoding, .bytes = data, .count = size};
    const Offset at = claim(b::size_of(info));
    const b::Status status = b::store(m_base, at, info);
    if (!status)
        throw std::runtime_error(what + ": CLINICAL_METADATA failed to store (field '" +
                                 std::string(status.field) + "')");
    m_clinical.store(at, std::memory_order_release);
    return at;
}

b::MetadataCreateInfo Builder_t::name_clinical(Offset offset, b::MetadataCreateInfo info)
{
    const Offset clinical = m_clinical.load(std::memory_order_acquire);
    if (clinical == APPENDING)
        throw std::logic_error("IFE Builder: METADATA filled while the clinical stream is "
                               "still being appended; fill it once append_clinical returns");
    if (clinical != k::NULL_OFFSET) {
        if (info.CLINICAL_OFFSET == k::NULL_OFFSET)
            info.CLINICAL_OFFSET = clinical;
        else if (info.CLINICAL_OFFSET != clinical)
            throw std::invalid_argument(
                "IFE Builder: METADATA names offset " + std::to_string(info.CLINICAL_OFFSET) +
                " as its clinical stream; append_clinical wrote it at " + std::to_string(clinical));
    }
    m_metadata.store(offset, std::memory_order_release);
    return info;
}

// ---- the write record, and the read side -------------------------------- //

std::vector<b::TileOffsetEntry> Builder_t::tile_offsets() const
{
    if (!m_table_ready.load(std::memory_order_acquire))
        throw std::logic_error("IFE Builder: tile_offsets before set_tile_table");
    // Every tile must be accounted for — a tile nobody appended is reported,
    // never published as NULL_TILE. Call once the appends have joined.
    const std::uint64_t total = m_layer_first.back();
    std::vector<b::TileOffsetEntry> tiles(total);
    for (std::uint64_t g = 0; g < total; ++g) {
        const Offset offset = m_slots[g].offset.load(std::memory_order_acquire);
        if (offset == UNWRITTEN)
            throw std::logic_error("IFE Builder: the tile at global index " +
                                   std::to_string(g) + " was never appended");
        tiles[g] = {.OFFSET = offset, .SIZE = m_slots[g].size};
    }
    return tiles;
}

namespace {

// RTM Cipher_02
/// Why a codebook's tiles' lane runs cannot be framed as VQ index streams, or
/// an empty string, with each tile's stream size written into @p stream_sizes
/// (0 for a tile whose stream is omitted).
std::string stream_sizes_error(const CipherCodebookInfo& book, std::vector<Size>& stream_sizes) {
    namespace cs = cipher_streams;
    stream_sizes.assign(book.tiles.size(), 0);
    for (Size tile = 0; tile < book.tiles.size(); ++tile) {
        const CipherTileLanes lanes = book.tiles[tile];
        if (lanes.empty()) continue;   // omitted: NULL_TILE, every cell entry 0
        if (lanes.size() > cs::MAX_LANES)
            return "tile " + std::to_string(tile) + " has " + std::to_string(lanes.size()) + " lanes; LANES is a u8";
        Size bytes = cs::LANES_BYTES + Size{cs::LENGTH_BYTES} * lanes.size();
        // Each lane's run is framed as its caller coded it; what it decodes to is
        // the decoder's to check (R-10.20.22).
        for (Size l = 0; l < lanes.size(); ++l) bytes += lanes[l].size();
        if (bytes > cs::MAX_STREAM_SIZE)
            return "tile " + std::to_string(tile) + "'s stream of " + std::to_string(bytes) +
                   " bytes is past SIZE's 24 bits";
        stream_sizes[tile] = bytes;
    }
    return {};
}

// RTM Cipher_02
/// Why one entry's input breaks the specification, or an empty string, with
/// each tile's cipher stream size written into @p stream_sizes (0 for a tile
/// whose stream is omitted). Checks what the input alone decides: the tile
/// count of the entry's layers is checked by validate_file_structure, since a
/// Builder over a slide already written has no tile table of its own. The
/// codebook's values, its D under the contract and each row's frequencies are
/// checked by the rules the validator applies (IFE_CipherStreams.hpp).
std::string cipher_entry_error(const CipherEntryInfo& entry, std::vector<Size>& stream_sizes) {
    namespace cs = cipher_streams;
    if (entry.firstLayer > entry.lastLayer)
        return "layers " + std::to_string(entry.firstLayer) + " to " + std::to_string(entry.lastLayer) +
               " are reversed";
    // Every entry names its model: a codebook corrects that model's output.
    if (entry.model.empty())
        return entry.codebook ? "a codebook needs its entry's ONNX model" : "the entry names no block";
    if (!entry.codebook) return {};
    const CipherCodebookInfo& book = *entry.codebook;
    // The codebook's shape and entry 0 by the rule the validator and the
    // Parser apply (codebook_shape_error); K is at least 2 past it.
    const std::string shape = cs::codebook_shape_error(book.k, book.d, book.dtype, book.multiplier, book.values);
    if (!shape.empty()) return shape;
    if (cs::codebook_breaks_contract(entry.contract, book.role, book.d))
        return "a codebook of D " + std::to_string(book.d) + " where its model's contract needs " +
               std::to_string(cs::RGB_CORRECTIONS_CELL_VALUES);
    if (book.frequencies.size() % book.k != 0)
        return std::to_string(book.frequencies.size()) + " frequencies are not whole rows of K " +
               std::to_string(book.k);
    const Size rows = book.frequencies.size() / book.k;
    if (rows > cs::MAX_ROWS)
        return std::to_string(rows) + " rows of frequencies, past ROWS' " + std::to_string(cs::MAX_ROWS);
    const std::string tables = cs::table_shape_error(book.precision, rows);
    if (!tables.empty()) return "the codebook's " + tables;
    for (Size r = 0; r < rows; ++r) {
        const std::span<const std::uint16_t> row = book.frequencies.subspan(r * book.k, book.k);
        const std::string why = cs::row_frequencies_error(book.precision, r, row.size(),
                                                          [row](std::uint64_t s) { return row[s]; });
        if (!why.empty()) return "the frequencies " + why;
    }
    return stream_sizes_error(book, stream_sizes);
}

// RTM Cipher_02
/// One tile's VQ index stream at @p out: LANES, each lane's length, then the
/// runs (spec, Cipher Stream Offsets Array).
void write_vq_stream(BYTE* out, CipherTileLanes lanes) {
    namespace cs = cipher_streams;
    *out = static_cast<BYTE>(lanes.size());
    for (Size l = 0; l < lanes.size(); ++l)
        ::Iris::File::store<std::uint32_t>(out + cs::LANES_BYTES + Size{cs::LENGTH_BYTES} * l,
                                           static_cast<std::uint32_t>(lanes[l].size()));
    out += cs::LANES_BYTES + Size{cs::LENGTH_BYTES} * lanes.size();
    for (const auto lane : lanes) {
        std::memcpy(out, lane.data(), lane.size());
        out += lane.size();
    }
}

}  // namespace

// RTM Cipher_02
CipherRunPlacement Builder_t::append_cipher(std::span<const CipherEntryInfo> infos)
{
    // IFE's own failures, so Builder::append_cipher's boundary returns their
    // codes: the first Builder call to return a Result (R-10.20.20; R-9 moves
    // the rest, whose throws ensure_open and claim keep until then).
    if (m_finalized.load(std::memory_order_acquire))
        throw Failure(FileError::BUILDER_FINALIZED,
                      "IFE Builder: append_cipher after finalize; the builder accepts no more writes");
    const auto refuse = [](const std::string& why) {
        throw Failure(FileError::CONFORMANCE, "IFE Builder: append_cipher: " + why);
    };
    // Every check of the input precedes the claim, so refused input takes no
    // space. One check follows it: whether the claimed run ends inside the u40
    // range, which depends on where the arena places the claim.
    if (infos.empty()) refuse("the cipher has no entries");
    std::vector<std::vector<Size>> stream_sizes(infos.size());
    for (Size i = 0; i < infos.size(); ++i) {
        const std::string why = cipher_entry_error(infos[i], stream_sizes[i]);
        if (!why.empty()) refuse("entries[" + std::to_string(i) + "]: " + why);
    }
    // Sorted by FIRST_LAYER, two ranges overlap only where they are adjacent.
    std::vector<Size> order(infos.size());
    for (Size i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(),
              [&infos](Size a, Size b) { return infos[a].firstLayer < infos[b].firstLayer; });
    for (Size n = 1; n < order.size(); ++n)
        if (infos[order[n]].firstLayer <= infos[order[n - 1]].lastLayer)
            refuse("entries[" + std::to_string(order[n]) + "]: serves layer " +
                   std::to_string(infos[order[n]].firstLayer) + ", which entries[" + std::to_string(order[n - 1]) +
                   "] also serves");

    // The blocks, after CIPHER and its entries, entry by entry; their sizes do
    // not depend on where they land, so the whole claim is sized first. Entries
    // passing the same model bytes share one model block (spec, Codec
    // Cipher): the first lays it down, and the rest name it.
    struct Placed {
        Size model = 0, codebook = 0, tables = 0, streams = 0;
        bool owns_model = false;
        std::uint16_t row_count = 0;                         ///< the tables' ROWS, at most MAX_ROWS (checked)
        std::vector<BYTE> rows;                              ///< the frequencies as stored
        std::vector<b::CipherStreamOffsetEntry> offsets;     ///< one a tile, NULL_TILE until placed
    };
    const auto model_of = [](const CipherEntryInfo& e) {
        return b::CipherOnnxModelCreateInfo{.CONTRACT = e.contract, .bytes = e.model.data(), .count = e.model.size()};
    };
    const auto codebook_of = [](const CipherCodebookInfo& book) {
        return b::CipherCodebookCreateInfo{.K = book.k, .D = book.d, .ROLE = book.role, .DTYPE = book.dtype,
                                           .MULTIPLIER = book.multiplier, .bytes = book.values.data(),
                                           .count = book.values.size()};
    };
    const auto tables_of = [](const CipherCodebookInfo& book, const Placed& p) {
        return b::CipherEntropyTablesCreateInfo{.PRECISION = book.precision, .ROWS = p.row_count,
                                                .bytes = p.rows.data(), .count = p.rows.size()};
    };
    const auto offsets_of = [](const Placed& p) {
        return b::CipherStreamOffsetsCreateInfo{.STREAM = k::CipherStreams::CIPHER_STREAM_VQ_INDICES,
                                                .entries = p.offsets};
    };
    std::vector<b::CipherEntry> entries(infos.size());
    Size head = b::size_of(b::CipherCreateInfo{.entries = entries});   // the codec cipher, its entries in it
    std::vector<Placed> placed(infos.size());
    std::map<std::tuple<const BYTE*, Size, k::ModelContracts>, Size> models;
    for (Size i = 0; i < infos.size(); ++i) {
        const CipherEntryInfo& e = infos[i];
        Placed& p = placed[i];
        const auto [it, first] = models.try_emplace({e.model.data(), e.model.size(), e.contract}, head);
        p.model = it->second;
        p.owns_model = first;
        if (first) head += b::size_of(model_of(e));
        if (!e.codebook) continue;
        // The tables' payload: each row's symbol count, K for every row here,
        // then the rows' frequencies (spec, Cipher Entropy Tables).
        const CipherCodebookInfo& book = *e.codebook;
        p.row_count       = static_cast<std::uint16_t>(book.frequencies.size() / book.k);   // whole rows, at most MAX_ROWS
        const Size counts = Size{p.row_count} * cipher_streams::TABLE_SYMBOL_COUNT_BYTES;
        p.rows.resize(counts + book.frequencies.size() * cipher_streams::TABLE_FREQUENCY_BYTES);
        for (Size r = 0; r < p.row_count; ++r)
            ::Iris::File::store<std::uint32_t>(p.rows.data() + cipher_streams::TABLE_SYMBOL_COUNT_BYTES * r, book.k);
        for (Size f = 0; f < book.frequencies.size(); ++f)
            ::Iris::File::store<std::uint16_t>(p.rows.data() + counts + cipher_streams::TABLE_FREQUENCY_BYTES * f,
                                               book.frequencies[f]);
        p.offsets.assign(stream_sizes[i].size(), {.OFFSET = k::NULL_TILE, .SIZE = 0});
        p.codebook = head;
        head += b::size_of(codebook_of(*e.codebook));
        p.tables = head;
        head += b::size_of(tables_of(*e.codebook, p));
        p.streams = head;
        head += b::size_of(offsets_of(p));
    }
    const Size run_size = head;
    Size total = run_size;
    for (const auto& sizes : stream_sizes)
        for (const Size bytes : sizes) total += bytes;

    // One claim: tiles other threads append cannot land inside the run.
    const Offset at = claim(total);
    // A cipher stream's OFFSET is u40: never `at + total > NULL_TILE`, which can wrap.
    if (at > k::NULL_TILE || k::NULL_TILE - at < total)
        throw Failure(FileError::VALUE_TOO_WIDE, "IFE Builder: append_cipher: a cipher of " + std::to_string(total) +
                                                     " bytes claimed at " + std::to_string(at) +
                                                     " ends past the 40-bit offset range of its streams");

    // The tiles' streams after the run, then every block in place, then the
    // entries naming them, then CIPHER.
    Size stream_at = run_size;
    for (Size i = 0; i < infos.size(); ++i)
        for (Size tile = 0; tile < stream_sizes[i].size(); ++tile) {
            if (stream_sizes[i][tile] == 0) continue;
            placed[i].offsets[tile] = {.OFFSET = at + stream_at,
                                       .SIZE   = static_cast<std::uint32_t>(stream_sizes[i][tile])};
            write_vq_stream(m_base + at + stream_at, infos[i].codebook->tiles[tile]);
            stream_at += stream_sizes[i][tile];
        }
    for (Size i = 0; i < infos.size(); ++i) {
        const CipherEntryInfo& e = infos[i];
        const Placed& p = placed[i];
        if (p.owns_model) fill(at + p.model, model_of(e));
        // Each slot once: a codebook's three blocks where the entry has one, NULL_OFFSET otherwise.
        const bool has_book = e.codebook != nullptr;
        entries[i] = {.FIRST_LAYER = e.firstLayer, .LAST_LAYER = e.lastLayer,
                      .ONNX_MODEL_OFFSET     = at + p.model,
                      .CODEBOOK_OFFSET       = has_book ? at + p.codebook : k::NULL_OFFSET,
                      .ENTROPY_TABLES_OFFSET = has_book ? at + p.tables : k::NULL_OFFSET,
                      .STREAM_OFFSETS_OFFSET = has_book ? at + p.streams : k::NULL_OFFSET};
        if (!has_book) continue;
        fill(at + p.codebook, codebook_of(*e.codebook));
        fill(at + p.tables, tables_of(*e.codebook, p));
        fill(at + p.streams, offsets_of(p));
    }
    fill(at, b::CipherCreateInfo{.entries = entries});
    return {.at = at, .runSize = run_size, .total = total};
}

std::vector<b::ImageEntry> Builder_t::image_entries() const
{
    std::lock_guard<std::mutex> lock(m_images_mutex);
    return m_images;                  // the entries as append_image recorded them
}

Parser Builder_t::query() const
{
    // A Parser over this Builder's own mapping — FastFHIR's
    // `Builder_t::query()`. The mapping stays the Builder's (it is writable);
    // the Parser is a read lens that SHARES the memory handle, so a read of
    // the arena is never re-implemented here. Meaningful once the stream has a
    // header; a file-backed `finalize` releases the mapping, after which a
    // reader opens the sealed file with create_parser.
    auto owner = std::make_shared<Iris::Memory>(m_memory);
    return Parser(std::make_shared<Parser_t>(
        FileAccessInfo{m_memory.base(), m_memory.capacity()},
        std::shared_ptr<const void>(std::move(owner))));
}

// ---- finalize and seal --------------------------------------------------- //

namespace {
// RTM Write_05
/// A generated block handle the summary lists, as require_valid() reads it.
template <class Block>
concept SummarizedBlock = requires(const Block& block) {
    { Block::type } -> std::convertible_to<const char*>;
    { block.__offset } -> std::convertible_to<Offset>;
    static_cast<bool>(block);
    { block.validate() } -> std::convertible_to<b::Status>;
};

// RTM Write_05
/// Refuses @p block unless its handle validates, so a finalize naming an
/// offset that holds no such block is refused with the check that failed
/// rather than summarized from whatever bytes lie there. @p named_by says
/// where the offset came from.
template <SummarizedBlock Block>
void require_valid(const Block& block, std::string_view named_by)
{
    if (!block)
        throw std::invalid_argument("IFE Builder: finalize: " + std::string(named_by) + " names " +
                                    std::string(Block::type) + " at " + std::to_string(block.__offset) +
                                    ", which does not validate: " + to_result(block.validate()).message);
}

// RTM Write_05
/// Fill the FILE_SUMMARY reserved at @p at with the blocks the caller placed:
/// each listed block's offset as the chain records it and its extent, header
/// and payload together, read through the generated handles of a file of
/// @p size bytes. The codec cipher's run is the placement `append_cipher`
/// returned, which must be the cipher the tile table names (SB-1.3).
void write_summary(BYTE* base, Offset at, Size size, const BuilderFinalizeInfo& info)
{
    const b::TILE_TABLE table{base, info.tileTable, size, b::VERSION_WRITTEN};
    const b::METADATA   metadata{base, info.metadata, size, b::VERSION_WRITTEN};
    require_valid(table, "BuilderFinalizeInfo::tileTable");
    require_valid(metadata, "BuilderFinalizeInfo::metadata");
    const b::LAYER_EXTENTS extents = table.layer_extents_offset();
    const b::TILE_OFFSETS  tiles   = table.tile_offsets_offset();
    const std::string the_table = "the TILE_TABLE at " + std::to_string(info.tileTable);
    require_valid(extents, the_table);
    require_valid(tiles, the_table);
    const Offset cipher = table.cipher_offset().__offset;   // NULL_OFFSET when the slide has none
    if (cipher != info.cipher.at)
        throw std::invalid_argument("IFE Builder: finalize: the TILE_TABLE names the codec cipher at " +
                                    std::to_string(cipher) + " and BuilderFinalizeInfo::cipher names " +
                                    std::to_string(info.cipher.at) +
                                    "; pass the placement append_cipher returned for the cipher the table names");
    const b::ICC_PROFILE icc = metadata.icc_color_offset();   // empty when none is encoded
    const bool has_icc = icc.__offset != k::NULL_OFFSET;
    const b::Status status = b::store(base, at, b::FileSummaryCreateInfo{
        .TILE_TABLE_OFFSET    = info.tileTable,
        .TILE_TABLE_SIZE      = table.extent(),
        .LAYER_EXTENTS_OFFSET = extents.__offset,
        .LAYER_EXTENTS_SIZE   = extents.extent(),
        .TILE_OFFSETS_OFFSET  = tiles.__offset,
        .TILE_OFFSETS_SIZE    = tiles.extent(),
        .METADATA_OFFSET      = info.metadata,
        .METADATA_SIZE        = metadata.extent(),
        .ICC_PROFILE_OFFSET   = icc.__offset,
        .ICC_PROFILE_SIZE     = has_icc ? icc.extent() : 0,
        .CIPHER_RUN_OFFSET    = cipher,
        .CIPHER_RUN_SIZE      = cipher == k::NULL_OFFSET ? 0 : info.cipher.runSize});
    if (!status)
        throw std::runtime_error("IFE Builder: finalize failed to write the FILE_SUMMARY at " + std::to_string(at) +
                                 ": " + to_result(status).message);
}
}  // namespace

void Builder_t::finalize(const BuilderFinalizeInfo& info)
{
    // RTM Cipher_02: the header and the length are the caller's on its arena.
    if (m_callers_arena)
        throw std::logic_error("IFE Builder: finalize on a Builder over the caller's arena; the file header "
                               "and the file's length are the caller's to write");
    // Both roots are required: a header naming NULL_OFFSET for either is a
    // file no reader opens. Checked before the header is written.
    if (info.tileTable == k::NULL_OFFSET)
        throw std::invalid_argument("IFE Builder: finalize without a tile table");
    if (info.metadata == k::NULL_OFFSET)
        throw std::invalid_argument("IFE Builder: finalize without a METADATA block");
    // A clinical stream is reachable only through the METADATA that names it.
    const Offset clinical = m_clinical.load(std::memory_order_acquire);
    if (clinical != k::NULL_OFFSET &&
        m_metadata.load(std::memory_order_acquire) != info.metadata)
        throw std::logic_error("IFE Builder: finalize names METADATA at " +
                               std::to_string(info.metadata) +
                               ", which the Builder did not fill, so nothing names the "
                               "clinical stream at " + std::to_string(clinical));
    const Offset summary = m_summary ? Offset{b::FILE_HEADER::header_size} : k::NULL_OFFSET;
    if (m_summary) write_summary(m_base, summary, m_head.load(std::memory_order_acquire), info);
    seal(b::FileHeaderCreateInfo{
        .FILE_REVISION     = info.revision,
        .TILE_TABLE_OFFSET = info.tileTable,
        .METADATA_OFFSET   = info.metadata,
        .SUMMARY_OFFSET    = summary});
}

void Builder_t::seal(::Iris::File::blocks::FileHeaderCreateInfo header)
{
    ensure_open("seal");
    // RTM Cipher_02: the header is the caller's on its arena.
    if (m_callers_arena)
        throw std::logic_error("IFE Builder: seal on a Builder over the caller's arena; the file header is the "
                               "caller's to write");

    // The one field the builder owns. The caller supplies every other header
    // field (the tile-table and metadata offsets they placed), but not this:
    // the committed head IS the file size, and restating it invites a mismatch.
    header.FILE_SIZE = static_cast<std::uint64_t>(m_head);

    const b::Status status = b::store(m_base, 0, header);
    if (!status)
        throw std::runtime_error(
            std::string("IFE Builder: seal failed to write the FILE_HEADER (block '") +
            status.block + "', field '" + status.field + "')");

    m_finalized.store(true, std::memory_order_release);

    // Anonymous: nothing is on disk. The bytes stay mapped and readable.
    if (m_path.empty()) return;

    // File-backed: release the mapping FIRST, then settle the file's length
    // from the reservation to the payload. Windows refuses SetEndOfFile on a
    // file with a mapped view (the old truncate-while-mapped failed there, and
    // no test truncated a file-backed arena, so CI never saw it); POSIX would
    // allow it, but one order for every platform is simpler. The file is then
    // complete and closed — what a caller needs to move it. Without the
    // truncate the file fails its own validate_file_structure, which compares
    // FILE_SIZE against the size the OS reports.
    m_memory.close();
    m_base = nullptr;
    std::error_code error;
    std::filesystem::resize_file(m_path, m_head.load(std::memory_order_acquire), error);
    if (error)
        throw std::system_error(error, "IFE Builder: could not truncate " +
                                       m_path.string() + " to its written size");
}

// =====================================================================
// Builder — the handle
// =====================================================================

Builder Builder::create(const BuilderCreateInfo& info)
{
    // The caller's arena: shared, never closed or truncated here (RTM Cipher_02).
    if (info.memory) {
        if (!*info.memory)
            throw std::invalid_argument("IFE Builder: the caller's arena is not mapped");
        return Builder(std::make_shared<Builder_t>(*info.memory, info));
    }
    // The arena is sized in std::size_t. On a 32-bit target (wasm32) a
    // reservation past that range cannot be made: refuse it by name rather than
    // let the conversion wrap the default 8 GiB to a few bytes.
    if constexpr (sizeof(std::size_t) < sizeof(Size))
        if (info.capacity > std::numeric_limits<std::size_t>::max())
            throw std::invalid_argument("IFE Builder: a " + std::to_string(info.capacity) +
                                        "-byte arena exceeds this platform's address space");
    // read_only stays false: a builder needs a writable mapping.
    Iris::Memory memory;
    const Iris::Result made = Iris::create_memory(
        Iris::MemoryCreateInfo{.capacity = static_cast<std::size_t>(info.capacity),
                               .filepath = info.filepath}, memory);
    if (made.failed())
        throw std::runtime_error("IFE Builder: could not create the arena (" +
                                 std::string(made.message) + ")");

    return Builder(std::make_shared<Builder_t>(memory, info));
}

void   Builder::set_tile_table(const BuilderTileTableInfo& info) const { get()->set_tile_table(info); }
Offset Builder::append_tile(uint32_t layer, uint32_t tile, const BYTE* data, Size size,
                            uint16_t z_planes) const {
    return get()->append_tile(layer, tile, data, size, z_planes);
}
void   Builder::append_null_tile(uint32_t layer, uint32_t tile) const { get()->append_null_tile(layer, tile); }
Offset Builder::append_image(const AssociatedImageInfo& info, const BYTE* data, Size size) const {
    return get()->append_image(info, data, size);
}
Offset Builder::append_clinical(constants::ClinicalEncodings encoding, const BYTE* data,
                                Size size) const {
    return get()->append_clinical(encoding, data, size);
}
std::vector<blocks::TileOffsetEntry> Builder::tile_offsets() const { return get()->tile_offsets(); }
// RTM Cipher_02
Result Builder::append_cipher(std::span<const CipherEntryInfo> entries, CipherRunPlacement& placement) const noexcept {
    return boundary("Builder::append_cipher", [this, entries, &placement] {
        placement = get()->append_cipher(entries);   // assigned only once the call returns
    });
}
std::vector<blocks::ImageEntry>      Builder::image_entries() const { return get()->image_entries(); }
Parser                               Builder::query() const { return get()->query(); }
void   Builder::finalize(const BuilderFinalizeInfo& info) const { get()->finalize(info); }
::Iris::File::Offset Builder::head()     const noexcept { return get()->head(); }
Size                 Builder::capacity() const noexcept { return get()->capacity(); }
bool                 Builder::is_finalized() const noexcept { return get()->is_finalized(); }

}  // namespace Iris::File
