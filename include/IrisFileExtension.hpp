/**
 * @file IrisFileExtension.hpp
 * @author Ryan Landvater
 * @brief The semantic layer: the public API, built on the generated block handles.
 * @date 2025-03-04
 *
 * @copyright Copyright (c) 2025 Ryan Landvater
 *
 * The part of the layer that is *not* generated, because it
 * encodes intent rather than layout: what to lift into RAM and what to leave
 * on disk, the order a file map is walked, what a recovery scan looks for.
 * Everything below it (offsets, widths, validation, block navigation) comes
 * from the spec JSON through generated_source/.
 *
 * The `Iris::File::Abstraction` structs below are the data model every consumer
 * reads — a change to one is a change to all of them.
 *
 * The entry points carry the house API shape: snake_case names, a single
 * `FileAccessInfo` argument (mapped pointer + size), and `Result` returns.
 * Every one is `noexcept`: no exception crosses this API. A function that
 * produces a value writes it through its last, non-`const` reference argument
 * and still returns the `Result`; the value is written only on success, so a
 * failed call leaves the caller's value as it was. One mechanism serves every
 * boundary, with no value-carrying result type, so a consumer handles every
 * failure the same way and none unwinds into its code. Iris-Slide consumes
 * this surface directly.
 */

#ifndef IRIS_FILE_EXTENSION_HPP
#define IRIS_FILE_EXTENSION_HPP


#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

// The IFE_EXPORT symbol-visibility scheme. Three states, not two: building
// the shared library exports; consuming that shared library imports;
// everything else — a static archive, an object library, a translation unit
// compiled straight into an executable — does neither and needs no attribute.
// CMake sets IFE_EXPORT_API=true when building the library (see
// CMakeLists.txt); consumers of a separately built shared library set
// IFE_IMPORT_API=true.
//
// This lives here rather than in a header of its own: this is the only
// header with exported symbols. The generated layer never exports (decision D
// — the block layer is deliberately out of the shared library), so the
// visibility scheme needs exactly one home.
#ifndef IFE_EXPORT_API
#define IFE_EXPORT_API      false
#endif
// Set this only when linking against a separately built IFE shared library.
#ifndef IFE_IMPORT_API
#define IFE_IMPORT_API      false
#endif

#ifndef IFE_EXPORT
    #if IFE_EXPORT_API
        #if defined(_MSC_VER)
        #define IFE_EXPORT  __declspec(dllexport)
        #else
        #define IFE_EXPORT  __attribute__ ((visibility ("default")))
        #endif
    #elif IFE_IMPORT_API
        #if defined(_MSC_VER)
        #define IFE_EXPORT  __declspec(dllimport)
        #else
        #define IFE_EXPORT
        #endif
    #else
        // Static or object linkage: no attribute. Default visibility is
        // hidden by CXX_VISIBILITY_PRESET (see CMakeLists).
        #define IFE_EXPORT
    #endif
#endif

#include "IrisTypes.hpp"
#include "IrisSlideTypes.hpp"

#include "IFE_Blocks.hpp"
// Iris::File::Window is the Emscripten windowed fetch (remote file ranges over
// HTTP). Native builds never use it; gating keeps it out of native
// consumers' translation units and out of the native install.
#ifdef __EMSCRIPTEN__
#include "IFE_Window.hpp"
#endif

namespace Iris {
class Memory;   ///< Iris-Headers' VMA (priv/IrisMemory.hpp); a Builder may build on a caller's
}

// The hierarchy is the namespace: `Iris::` is the core (Iris-Headers — Result,
// Buffer, Memory, …), `Iris::File::` is this repository, and a codec builds on
// both. Nesting is why this layer sees `Iris::` names without a using-directive.
namespace Iris::File {
// IFE also composes the Iris-Headers vocabulary that lives in its
// `IrisSlide` namespace — `Encoding`, `Metadata`, `AssociatedImageInfo`,
// `MetadataType`, … (IrisSlideTypes.hpp). Those types describe what is in the
// file, and IFE depends on Iris-Headers, not on the Iris-Slide repository; the
// namespace is named for that library, its main consumer. Narrow this to
// explicit `using IrisSlide::X;` declarations if the breadth is ever a problem.
using namespace IrisSlide;

namespace Abstraction {
struct File;
}  // namespace Abstraction

// MARK: - ENTRY METHODS

/// Why an IFE call failed: the code of every failure Result this library
/// returns, under `Domain::IRIS_FILE_EXTENSION`, read back with
/// `result.code_as<FileError>()`. The message carries the offending value
/// (the block, field, byte position, and what was found against what was
/// expected).
///
/// The first thirteen name the structural checks every generated block runs
/// (`blocks::Check`) one for one; the rest are what the runtime finds beyond a
/// single block.
enum class FileError : std::uint32_t {
    NOT_CONSTRUCTED,        ///< a block does not fit within the file
    OUT_OF_BOUNDS,          ///< an offset points outside the file
    BAD_VALIDATION,         ///< VALIDATION does not equal the block's own offset
    BAD_RECOVERY,           ///< RECOVERY is not this block's tag
    BAD_CONSTANT,           ///< a constant field does not hold its sentinel
    BAD_STRIDE,             ///< STRIDE is narrower than the entry it must hold
    ARRAY_OVERRUN,          ///< an entry run extends past the end of the file
    CYCLE,                  ///< an offset chain returns to a block already on the path
    TOO_DEEP,               ///< a chain is longer than a reader will follow
    BAD_NESTED_VALUE,       ///< a nested attribute value is not a whole number of offsets
    CONFORMANCE,            ///< a normative clause of the specification was violated
    PAYLOAD_OVERRUN,        ///< a block's declared payload extends past the end of the file
    VALUE_TOO_WIDE,         ///< a value wider than its packed field; nothing was written
    UNRECOGNIZED_CHECK,     ///< a generated check this runtime does not know
    BAD_TILE_ENTRY,         ///< a tile-offsets or cipher-stream-offsets entry names bytes the file does not hold, or a stream starting inside the file header
    BAD_ANNOTATION_GROUP,   ///< an annotation group names annotations that do not exist
    OUT_OF_MEMORY,          ///< an allocation failed: the diagnostic, or the structure being read
    // Added 2026-11-25 (R-8), when the read path stopped throwing across the
    // API: what the exceptions it threw used to say.
    NO_SUCH_TILE,           ///< a layer or tile index the slide does not have
    NO_SUCH_IMAGE,          ///< no associated image carries the label asked for
    NOT_MAPPED,             ///< the file could not be mapped (missing, unreadable or empty)
    TOO_LARGE,              ///< an attribute structure expands past the nodes a reader will lift
    UNEXPECTED_EXCEPTION,   ///< an exception IFE does not throw reached a public function
    SYSTEM_ERROR,           ///< the operating system refused a resource (a thread that would not start)
    OUTPUT_TOO_SMALL,       ///< the caller's output span cannot hold what the call returns
    // Added 2026-12-03 (R-10.20.20), the first Builder call to return a
    // Result; R-9 moves the rest of the Builder onto them.
    BUILDER_FINALIZED,      ///< a write to a Builder after `finalize`
    ARENA_EXHAUSTED,        ///< the Builder's arena cannot hold a claim; reserve a larger capacity
    // Added 2026-12-03 (R-10.20.21), when the entropy-table lens returned
    // Results.
    NO_SUCH_ROW,            ///< an entropy-table row, or a symbol of one, the block does not hold
};

/// Access to a mapped Iris file: the identity every file-level operation takes.
///
/// The file must be mapped read-only; the abstraction never writes through it.
/// A single argument keeps the entry points Vulkan-shaped — the receiver is
/// the struct — so a future access option (a Window for remote ranges, a
/// write intent) extends the struct, never the signature.
struct IFE_EXPORT FileAccessInfo {
    const BYTE* file_ptr  = nullptr;   ///< Read-only mapping of the file.
    Size        file_size = 0;         ///< Bytes available at file_ptr.
};

/// Quick check that a file opens with an Iris header: the magic number, the
/// recovery tag, and that the header fits within the mapping. This does NOT
/// validate — no offset is followed and no block below the header is read.
/// Use validate_file_structure for that.
///
/// A succeeded() Result means the header matches. Anything else is a failure
/// Result carrying a FileError and a message, which means rejecting a file costs a formatted string:
/// worth knowing when the caller is sorting a directory rather than opening a
/// slide it already expects to be one.
Result               IFE_EXPORT is_iris_slide_file      (const FileAccessInfo&) noexcept;

/**
 * @brief Performs deep file validation checks to ensure stuctural offsets are valid. This does NOT perform
 * specification validations.
 *
 * This performs a tree validation of objects and sub-objects to ensure their offsets properly.
 */
Result               IFE_EXPORT validate_file_structure (const FileAccessInfo&) noexcept;

/// One tile's VQ index stream as its rANS lane runs, each coded under the
/// specification's `cipher_rans` parameters by the caller's coder; the Builder
/// frames them as given. Empty to omit the tile's stream, which then decodes as
/// codebook entry 0 throughout.
using CipherTileLanes = std::span<const std::span<const BYTE>>;

/// A codebook, its entropy table and the index stream of every tile of its
/// entry's layers, for `Builder::append_cipher` (spec, Cipher Codebook to
/// Cipher Stream Offsets Array).
struct IFE_EXPORT CipherCodebookInfo {
    uint32_t                   k     = 0;    ///< entries, entry 0 included
    uint16_t                   d     = 0;    ///< values in each entry
    constants::CodebookRoles   role  = constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL;
    constants::CodebookDtypes  dtype = constants::CodebookDtypes::CODEBOOK_INT8;
    float                      multiplier = 1.0f; ///< from an int8 value to the value it represents (MULTIPLIER); 1.0 for any other DTYPE
    std::span<const BYTE>      values;       ///< K x D values of DTYPE, entry 0 all zero
    uint8_t                    precision = 16;   ///< probability bits of the entropy table
    std::span<const uint16_t>  frequencies;  ///< ROWS x K, each row summing to 2^precision
    std::span<const CipherTileLanes> tiles;  ///< one a tile of the entry's layers, in tile offsets order
};

/// One entry of the codec cipher `Builder::append_cipher` lays out: the layers
/// it serves and the blocks they use (spec, Codec Cipher). Entries
/// passing the same model bytes, by address and length, with one contract,
/// share one model block.
struct IFE_EXPORT CipherEntryInfo {
    uint16_t firstLayer = 0;   ///< the lowest-resolution layer this entry serves
    uint16_t lastLayer  = 0;   ///< the highest-resolution layer this entry serves
    constants::ModelContracts contract = constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS;
    std::span<const BYTE> model;     ///< the ONNX model bytes, stored verbatim
    const CipherCodebookInfo* codebook = nullptr;   ///< none: an ONNX model alone
};

/// One cipher entry and the blocks it names, zero-copy, from
/// `Parser::cipher_entry` (spec, Codec Cipher). Every span points into
/// the parser's mapping and is valid while the mapping is; a multi-byte value
/// in one is little-endian, read with `Iris::File::load` ("IFE_Bytes.hpp"). A
/// slot the entry leaves empty is std::nullopt.
struct IFE_EXPORT CipherEntryView {
    /// The model the entry's layers run (spec, Cipher ONNX Model).
    struct Model {
        constants::ModelContracts contract = constants::ModelContracts::MODEL_CONTRACT_UNDEFINED;
        std::span<const BYTE>     bytes;   ///< a serialized ONNX ModelProto, verbatim
    };
    /// The codebook a VQ index names an entry of (spec, Cipher Codebook).
    struct Codebook {
        uint32_t                  k     = 0;    ///< entries, entry 0 included
        uint16_t                  d     = 0;    ///< values in each entry
        constants::CodebookRoles  role  = constants::CodebookRoles::CODEBOOK_ROLE_UNDEFINED;
        constants::CodebookDtypes dtype = constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED;
        float                     multiplier = 0.0f; ///< from an int8 value to the value it represents (MULTIPLIER)
        std::span<const BYTE>     values;       ///< K x D values of DTYPE, entry by entry
    };
    /// The probability tables the entry's streams are coded against (spec,
    /// Cipher Entropy Tables).
    /// A lens over the block's payload as validated, so a read builds nothing
    /// (D14): the accessors find a row in place.
    struct IFE_EXPORT EntropyTables {
        uint8_t  precision = 0;   ///< each row sums to 2^precision
        uint16_t rowCount  = 0;   ///< ROWS; a VQ index stream codes with row 0
        /// Each row's u32 symbol count, then every row's u16 frequencies, each
        /// row its own length.
        std::span<const BYTE> payload;
        /// Row @p r's symbol count, through @p count. NO_SUCH_ROW past
        /// `rowCount`; PAYLOAD_OVERRUN where the payload is shorter than its
        /// counts say, which a view the Parser handed out never is.
        [[nodiscard]] Result symbols(uint16_t r, uint32_t& count) const noexcept;
        /// Row @p r's frequencies, a little-endian u16 for each symbol, through
        /// @p frequencies. Refuses as `symbols` does.
        [[nodiscard]] Result row(uint16_t r, std::span<const BYTE>& frequencies) const noexcept;
        /// Symbol @p s's frequency in row @p r, through @p value.
        /// NO_SUCH_ROW past the rows or past the row's symbols.
        [[nodiscard]] Result frequency(uint16_t r, uint32_t s, uint16_t& value) const noexcept;
    };
    uint16_t firstLayer = 0;   ///< the lowest-resolution layer the entry serves
    uint16_t lastLayer  = 0;   ///< the highest-resolution layer the entry serves
    std::optional<Model>         model;
    std::optional<Codebook>      codebook;
    std::optional<EntropyTables> entropyTables;
    /// The format of the entry's cipher streams, whose lanes
    /// `Parser::cipher_lanes` hands out.
    std::optional<constants::CipherStreams> streams;
};

/// Where `Builder::append_cipher` laid a cipher down: the run from `at`, CIPHER
/// first, then the tiles' cipher streams, `total` bytes in all. `runSize` is
/// the run alone, FILE_SUMMARY's CIPHER_RUN_SIZE.
struct IFE_EXPORT CipherRunPlacement {
    Offset at      = ::Iris::File::constants::NULL_OFFSET;
    Size   runSize = 0;
    Size   total   = 0;
};

/**
 * @brief Abstract the Iris file structure into memory for quick data access,
 *        writing it to @p file.
 *
 * Validates what it reads, and never repairs. Every block it follows must pass
 * validate() -- both witnesses agree, and every length the block declares fits
 * the file -- or this returns a failure Result whose FileError is the check
 * that failed and whose message names the block, its byte and the value it
 * holds; @p file is then left as it was. A structurally damaged file is
 * therefore refused here, not opened. To reopen one, run the recovery engine (being rebuilt against
 * FastFHIR's census design) and call this again. validate_file_structure()
 * checks the whole graph without building anything; this checks the blocks it
 * lifts, as it lifts them.
 *
 * Until RC-10.1 this read the bytes it was pointed at without checking them:
 * one flipped bit in a length field read a gigabyte past an 832-byte file.
 *
 * This is a convenience function that maps the entire file structure into memory using the below
 * defined obejcts within the Iris::File::Abstraction namespace. These objects will allow quick lookup
 * of data. Please note: Abstractions will lift object parameters but not object data (for example,
 * if an image is abstracted, the encoding algorithm (JPEG/PNG/AVIF), width, height, byte offset location,
 * and number of bytes will be lifted; however the actual image bytes will remain untouched and must be
 * separately read. This keeps the abstraction layer quick but removes memory bloat.
 */
// START HERE: THIS IS THE MAIN ENTRY FUNCTION TO THE FILE
[[nodiscard]] Result IFE_EXPORT abstract_file_structure (const FileAccessInfo&, Abstraction::File& file) noexcept;

// MARK: - READ (PARSER)

class Parser_t;   ///< the read BODY — defined in "IFE_Parser.hpp"

/**
 * @brief The public READ handle for a mapped Iris file.
 *
 * Derives from `std::shared_ptr<Parser_t>`, so it IS the pointer it stands for:
 * copy it freely, pass it by value, test it with `if (parser)`. The `.` methods
 * are the read API a consumer uses; the body (`Parser_t`) is reached with `->`
 * when you include "IFE_Parser.hpp" — where the modification surface
 * (generate_file_map) lives. This mirrors the write handle `Builder` beside it
 * and FastFHIR's own `Parser` / `Builder` pair.
 *
 * Two ways to bind one. `create_parser({.filepath = path}, parser)` maps the file read-only and OWNS
 * the mapping: it stays mapped for as long as any copy of the handle lives, so
 * a reader that keeps the Parser keeps its bytes. `Parser(FileAccessInfo)`
 * BORROWS a mapping the caller owns, exactly as `FileAccessInfo` documents.
 * Binding is nearly free — nothing is lifted until the abstraction is asked
 * for, and then it is lifted once.
 *
 * THE SPLIT. A parser owns access to the file: the mapping, validation, the
 * lifted structure, and bounds-checked byte spans. It never decodes a stream;
 * that is the application's (a codec's) job.
 *
 * Every read method is `noexcept` and returns a `Result`, writing what it
 * reads through its last argument only on success.
 */
class Parser : public std::shared_ptr<Parser_t>
{
    using Base = std::shared_ptr<Parser_t>;
public:
    using Base::Base;      // every shared_ptr constructor
    using Base::reset;     // keep reset() beside the body's reset forwarders

    Parser() noexcept = default;
    Parser(std::nullptr_t) noexcept {}
    Parser(std::shared_ptr<Parser_t> body) noexcept : Base(std::move(body)) {}

    /// Bind to a mapping the caller owns (borrowed). Defined in the cpp (it
    /// needs the complete body).
    explicit Parser(const FileAccessInfo& info);

    /// Quick header check (magic, recovery tag, header fits). Does not validate.
    Result is_iris_slide_file() const noexcept;
    /// Deep structural validation of every offset in the graph.
    Result validate_file_structure() const noexcept;
    /// Lift the file structure into @p file (a fresh copy on each call;
    /// `abstraction()` lifts once and keeps it). Fails as the free
    /// `abstract_file_structure` does.
    [[nodiscard]] Result abstract_file_structure(Abstraction::File& file) const noexcept;

    /// Point @p file at the lifted structure, lifted once on first use and
    /// kept for the life of the parser's body. Thread-safe. A pointer to the
    /// one cached lift, so the read path copies nothing (D14). On a
    /// structurally damaged file every call fails as `abstract_file_structure`
    /// does and @p file is left as it was.
    [[nodiscard]] Result abstraction(const Abstraction::File*& file) const noexcept;

    /// The compressed stream of one tile, zero-copy, into @p stream. Empty for
    /// a NULL_TILE entry — "no tile at this grid position", an expected
    /// outcome and a success; a real tile is never empty. A layer or tile the
    /// slide does not have is NO_SUCH_TILE, naming the index.
    [[nodiscard]] Result tile(uint32_t layer, uint32_t tile, std::span<const BYTE>& stream) const noexcept;

    /// One tile's VQ index stream as its rANS lane runs, zero-copy: lane l's
    /// run into @p lanes[l] and the lane count into @p count (spec, Cipher
    /// Stream Offsets Array). A tile whose stream is omitted, or a slide with
    /// no cipher stream offsets, gives @p count 0, an expected outcome: every
    /// cell decodes as codebook entry 0. A stream with more lanes than
    /// @p lanes holds is OUTPUT_TOO_SMALL, naming the count; a layer or tile
    /// the slide does not have is NO_SUCH_TILE; a stream starting inside the
    /// file header, or one its entry has no place for, is BAD_TILE_ENTRY.
    /// Outputs are written only on success. A lane is handed out as framed: whether its run holds a state
    /// and whole words the rANS decoder checks, under the specification's
    /// cipher_rans parameters.
    [[nodiscard]] Result cipher_lanes(uint32_t layer, uint32_t tile, std::span<std::span<const BYTE>> lanes,
                                      uint8_t& count) const noexcept;

    /// The cipher entry serving @p layer and the blocks it names, zero-copy,
    /// into @p entry (spec, Codec Cipher). std::nullopt when the slide
    /// has no cipher or no entry serves the layer, an expected outcome. A block
    /// the entry names that does not validate, a codebook that is not K x D
    /// values, or entropy tables that are not ROWS distributions is
    /// CONFORMANCE, naming the entry and the fault; a layer the slide does not
    /// have is NO_SUCH_TILE. @p entry is written only on success.
    [[nodiscard]] Result cipher_entry(uint32_t layer, std::optional<CipherEntryView>& entry) const noexcept;

    /// How many focal planes the tile's stream carries, into @p planes: 1 on a
    /// single-plane layer, 0 for a NULL_TILE entry, otherwise the count its
    /// tile frame records (every stream of a Z-stacked layer is framed; the
    /// abstraction has already refused a file where one is not). Under
    /// TILE_ENCODING_AV1 the stream holds this many shown frames, one per
    /// plane. A layer or tile the slide does not have is NO_SUCH_TILE.
    [[nodiscard]] Result tile_planes(uint32_t layer, uint32_t tile, uint16_t& planes) const noexcept;

    /// The compressed stream of one associated image, zero-copy, into
    /// @p stream. NO_SUCH_IMAGE, naming the label, if no image carries it.
    [[nodiscard]] Result image(const std::string& label, std::span<const BYTE>& stream) const noexcept;

    /// The borrowed mapping this parser reads.
    const FileAccessInfo& info() const noexcept;
    /// Pointer to the first mapped byte.
    const BYTE* data() const noexcept;
    /// Bytes available at @ref data.
    Size size() const noexcept;
};

/// What `create_parser` maps: a slide file, opened read-only, whose mapping
/// the parser then owns.
struct IFE_EXPORT ParserDesc {
    std::filesystem::path filepath;   ///< the slide to map
};

/// Map @p desc's file read-only and bind @p parser to it; the parser owns the
/// mapping for as long as any copy of the handle lives. The file is not
/// validated here — `validate_file_structure()` does that, and `abstraction()`
/// checks what it lifts. A file that cannot be mapped (missing, unreadable, or
/// empty) is NOT_MAPPED, naming the path, and leaves @p parser as it was.
[[nodiscard]] Result IFE_EXPORT create_parser(const ParserDesc& desc, Parser& parser) noexcept;

// MARK: - WRITE (BUILDER)

/// Parameters for creating a writer over a fresh arena.
struct IFE_EXPORT BuilderCreateInfo {
    /// Reserved address range: sparse, so only touched pages cost RAM or disk,
    /// and never remapped — the base must not move under lock-free writers — so
    /// exhausting it is terminal. A caller writing a larger file passes more.
    /// Tile streams cannot be addressed past 2^40 (the u40 tile OFFSET), so a
    /// reservation beyond that buys nothing for tiles.
    Size                  capacity = Size{8} << 30;   // 8 GiB
    /// Where to write, created if absent. The caller chooses it — naming and
    /// moving files is the application's job; the builder writes where it is
    /// told and leaves the file complete and closed at `finalize`. Empty selects
    /// an anonymous arena (for a stream never destined for disk).
    std::filesystem::path filepath = {};
    /// Precede each tile stream with a tile frame (11 bytes: its global tile
    /// index and plane count, laid out backward from the stream's first byte).
    /// Optional on a single-plane layer, and encouraged — the frame is what
    /// lets recovery put a stream back in the right place — but it costs bytes.
    /// Ignored for a Z-stacked layer, where every stream is framed regardless:
    /// the frame is the only place the format records a tile's plane count.
    bool                  tile_frames = true;
    /// The caller's own arena to build on, in place of one the Builder makes:
    /// a writable mapping, such as an encoder's of a slide it already wrote,
    /// with room past its end. `capacity` and `filepath` are then the arena's
    /// own and are ignored. The Builder shares the mapping and never closes or
    /// truncates it.
    const ::Iris::Memory* memory = nullptr;
    /// With `memory`: where the first claim lands, the slide's FILE_SIZE. The
    /// bytes before it, the file header included, are the caller's, so
    /// `finalize` and `seal` refuse on such a Builder; the caller writes its
    /// header's fields and the file's length.
    Offset                head = 0;
    /// Reserve the FILE_SUMMARY block right after the file header and fill it
    /// at `finalize` with the blocks the caller placed, so a reader that
    /// fetches byte ranges takes the header and the summary in its first
    /// request (D32). The summary has a fixed size, so it is reserved before
    /// the first claim, and the blocks it lists are wherever the caller put
    /// them (D7). False writes no summary: SUMMARY_OFFSET is NULL_OFFSET and the
    /// first claim lands right after the header. Ignored with `memory`, whose
    /// header is the caller's.
    bool                  summary = true;
};

/// The tile pyramid, declared once before any tile is appended. The same shape
/// `Abstraction::TileTable` reads back, minus the tile placements the builder
/// records itself.
struct IFE_EXPORT BuilderTileTableInfo {
    Encoding              encoding   = TILE_ENCODING_UNDEFINED;
    Format                format     = FORMAT_UNDEFINED;
    /// Width, height, and per layer the tile grid and scale. Layer 0 is the
    /// lowest-resolution layer.
    Extent                extent;
    /// Per layer, the greatest number of focal planes any one tile carries.
    /// Empty, 0 and 1 all mean single-plane; more than 1 makes the layer
    /// Z-stacked, and every stream of it is then framed.
    std::vector<uint16_t> planes;
    /// Edge length in pixels of the slide's square tiles.
    uint16_t              tileLength = 256;
};

/// What `Builder::finalize` writes into the FILE_HEADER: the two roots the
/// caller placed, and the revision. The builder fills FILE_SIZE itself.
struct IFE_EXPORT BuilderFinalizeInfo {
    /// The TILE_TABLE block the caller placed (block tier: `append`).
    Offset   tileTable = ::Iris::File::constants::NULL_OFFSET;
    /// The METADATA block the caller placed (block tier: `append` or `fill`).
    Offset   metadata  = ::Iris::File::constants::NULL_OFFSET;
    /// FILE_REVISION.
    uint32_t revision  = 0;
    /// Where `append_cipher` laid the codec cipher down, when the tile table
    /// names one: the summary's CIPHER_RUN_OFFSET and CIPHER_RUN_SIZE. Its `at`
    /// must equal the tile table's CIPHER_OFFSET, NULL_OFFSET when there is none.
    CipherRunPlacement cipher = {};
};

class Builder_t;   ///< the write BODY — defined in "IFE_Builder.hpp"

/**
 * @brief The public WRITE handle for an Iris file.
 *
 * Derives from `std::shared_ptr<Builder_t>`, so it IS the pointer it stands
 * for: copy it freely, pass it by value, test it with `if (builder)`. The `.`
 * methods are the API a producer uses; the body (`Builder_t`) is reached with
 * `->` when you include "IFE_Builder.hpp", where the block-level tier lives
 * (`claim`, `append(XxxCreateInfo)`, `seal`). This mirrors FastFHIR's
 * `Builder` / `Builder_t` and the read handle `Parser` beside it.
 *
 * THE SPLIT. A builder controls how the stream is mutated: it claims space at
 * the head and fills it, records where each tile landed, frames the tiles, and
 * checks every tile was accounted for. It does NOT choose the layout. Every
 * `append_*` lands at the head when it is called, so the order of the calls is
 * the order on disk, and that order is the caller's to decide — as it is for a
 * FastFHIR Builder. It starts no threads and schedules no work — `append_tile`
 * is safe to call from many threads at once, but which thread encodes which
 * tile is the caller's business. It does not choose or move files: the caller
 * names the file and moves it once `finalize` returns.
 *
 * Usage: `create` → `set_tile_table` → `append_tile` / `append_null_tile` for
 * every tile (any order, any threads), `append_image` per associated image
 * and at most one `append_clinical` → compose the structure in the order you choose through the block tier
 * (`builder->append` / `claim` + `fill`), building the tile offsets from
 * `tile_offsets()` and the images array from `image_entries()` → `finalize`
 * with the tile table and metadata offsets.
 */
class Builder : public std::shared_ptr<Builder_t>
{
    using Base = std::shared_ptr<Builder_t>;
public:
    using Base::Base;      // every shared_ptr constructor
    using Base::reset;     // keep reset() beside the body's reset forwarders

    Builder() noexcept = default;
    Builder(std::nullptr_t) noexcept {}
    Builder(std::shared_ptr<Builder_t> body) noexcept : Base(std::move(body)) {}

    /** @brief Create a writer over a fresh arena, or over the caller's
     *         (`BuilderCreateInfo::memory`) from its `head`. Throws if the
     *         arena cannot be mapped, and std::invalid_argument for a caller's
     *         arena that is not mapped or a head inside the file header or past
     *         the arena. */
    static Builder create(const BuilderCreateInfo& info);

    /** @brief Declare the tile pyramid. Once, before any tile is appended.
     *  @throws std::logic_error if called twice or after `finalize`;
     *          std::invalid_argument for no layers, or `planes` of the wrong
     *          length. */
    void set_tile_table(const BuilderTileTableInfo& info) const;

    /**
     * @brief Write one compressed tile stream and record where it landed.
     *
     * Thread-safe. @p layer and @p tile address the grid (row-major within the
     * layer); @p z_planes is the number of focal planes this stream carries (0
     * or 1 on a single-plane layer, at most the layer's `planes` on a
     * Z-stacked one). Returns the stream's offset — the anchor the tile
     * offsets entry names; a frame, when written, sits just before it. Under
     * TILE_ENCODING_AV1, @p data is a bare AV1 sequence in the Low Overhead
     * Bitstream Format with one shown frame per plane. The Builder stores the
     * bytes without parsing them.
     *
     * @throws std::logic_error before `set_tile_table` or after `finalize`,
     *         or if the tile was already appended; std::out_of_range for a bad
     *         layer or tile;
     *         std::invalid_argument for an empty stream, one of 16 MiB or
     *         more, or a plane count the layer does not allow.
     */
    Offset append_tile(uint32_t layer, uint32_t tile, const BYTE* data, Size size,
                       uint16_t z_planes = 0) const;

    /** @brief Record that there is no tile at this grid position (NULL_TILE).
     *         Thread-safe; writes no bytes. Same errors as `append_tile`. */
    void append_null_tile(uint32_t layer, uint32_t tile) const;

    /** @brief Write one associated image (label + compressed stream) and record
     *         its entry for `image_entries`. Returns the IMAGE_BYTES block's
     *         offset.
     *  @throws std::invalid_argument for a retired encoding
     *          (IMAGE_ENCODING_PNG, deprecated since IFE 1.1; the message
     *          names it), an empty stream, a label longer than 65535 bytes,
     *          or a label already appended. A refused image writes nothing. */
    Offset append_image(const AssociatedImageInfo& info, const BYTE* data, Size size) const;

    /**
     * @brief Write the file's clinical metadata stream (HL7 v2, FHIR as JSON,
     *        or FastFHIR) as one CLINICAL_METADATA block, and return its offset.
     *
     * The stream is the only place patient identity belongs (spec
     * ife-clinical-metadata); dropping it de-identifies the slide. The bytes
     * are carried unmodified and never parsed. METADATA names the stream: a
     * METADATA filled afterwards through the block tier with CLINICAL_OFFSET
     * left NULL_OFFSET is stored naming this block, so call this before
     * filling METADATA (claim METADATA early if it must sit earlier on disk).
     * Thread-safe.
     *
     * @throws std::invalid_argument for CLINICAL_UNDEFINED or a value
     *         clinical_encodings does not define, an empty stream, or one
     *         past the u32 COUNT; std::logic_error for a second stream (the
     *         message names the first's offset), a stream after METADATA was
     *         filled, or after `finalize`. A refused stream writes nothing.
     */
    Offset append_clinical(constants::ClinicalEncodings encoding, const BYTE* data,
                           Size size) const;

    // The structure blocks are the caller's to compose: the Builder placed the
    // tiles and the images, so it reports what it placed, and the caller names
    // each block (TileOffsetsCreateInfo, LayerExtentsCreateInfo, …) and its
    // order. These two are that report — write state, not a read of the file.

    /** @brief Every tile's placement, in global tile-index order (layer 0's
     *         tiles first), as `append_tile` / `append_null_tile` recorded it.
     *  @throws std::logic_error before `set_tile_table`, or for a tile that was
     *         never appended. Call once every append has joined. */
    std::vector<blocks::TileOffsetEntry> tile_offsets() const;
    /**
     * @brief Lay a slide's codec cipher down at the head, in one claim: CIPHER
     *        with its entries, then for each entry its ONNX model and, with a
     *        codebook, its block, its entropy table and its cipher stream
     *        offsets, then each tile's stream framed from its lane runs (spec,
     *        Codec Cipher).
     *
     * Every block is filled in place, so each slot holds the offset its block
     * takes. On a Builder over a slide already written
     * (`BuilderCreateInfo::memory`) the caller then points
     * TILE_TABLE.CIPHER_OFFSET at `at`, sets FILE_SUMMARY's CIPHER_RUN pair and
     * FILE_SIZE, and validates with `validate_file_structure`, which also
     * checks what the entries alone cannot: each entry's layers against the
     * pyramid, and its codebook's tile count against those layers' tiles.
     *
     * @p placement is written only on success. Failures, each naming the
     * offending value:
     * - CONFORMANCE, before anything is claimed, for input that would break
     *   the specification, naming the entry and what;
     * - BUILDER_FINALIZED after `finalize`;
     * - ARENA_EXHAUSTED when the arena cannot hold the run and its streams;
     * - VALUE_TOO_WIDE, after the claim, when the run would end past the
     *   40-bit offset range its stream entries hold.
     */
    [[nodiscard]] Result append_cipher(std::span<const CipherEntryInfo> entries,
                                       CipherRunPlacement& placement) const noexcept;

    /** @brief The associated-image entries, in append order, as `append_image`
     *         recorded them — the source a caller composes `ImagesCreateInfo`
     *         from. */
    std::vector<blocks::ImageEntry> image_entries() const;

    /** @brief A Parser over the builder's own mapping, so a read is never
     *         re-implemented here (FastFHIR's `Builder_t::query()`). Meaningful
     *         once the stream has a header: a mounted stream, or after
     *         `finalize`. */
    Parser query() const;

    /**
     * @brief Seal the file: write the FILE_HEADER naming @p info's tile table
     *        and metadata, with FILE_SIZE the committed head.
     *
     * A file-backed builder releases its mapping and truncates the file to its
     * written size, leaving it closed for the caller to move. After this the
     * builder accepts no more writes. Call it once every append has joined.
     * @throws std::invalid_argument, before any write, if either root is
     *         NULL_OFFSET; std::logic_error if a clinical stream was appended
     *         and @p info names a METADATA the Builder did not fill, which
     *         would leave the stream unreferenced.
     */
    void finalize(const BuilderFinalizeInfo& info) const;

    /** @brief The committed write head — the offset the next block lands at. */
    ::Iris::File::Offset head() const noexcept;

    /** @brief The arena's reserved extent in bytes. */
    Size capacity() const noexcept;

    /** @brief Whether `finalize` / `seal` has run; a finalized builder accepts
     *         no more writes. */
    [[nodiscard]] bool is_finalized() const noexcept;
};

// generate_file_map and its file-map value types (FileMap, MapEntryType, Gap,
// ...) live in "IFE_Recovery.hpp", with the recovery engine. A consumer that
// only READS a slide includes this header alone and never sees them.

// MARK: - FILE ABSTRACTIONS
// The file abstractions pull light-weight
// representations of the on-disk information
// such as critial offset locations and sizes
// of larger image or vector payloads
namespace Abstraction {

/// Extracted file header information.
struct IFE_EXPORT Header {
    Size     fileSize   = 0;
    uint32_t extVersion = 0;
    uint32_t revision   = 0;
};

/// RESERVED FOR FUTURE IRIS SLIDE IMPLEMENTATION.
struct IFE_EXPORT Cipher {
    Offset offset = ::Iris::File::constants::NULL_OFFSET;
};

/// Compressed tile data byte offset and size within the slide file.
struct IFE_EXPORT TileEntry {
    Offset   offset = ::Iris::File::constants::NULL_OFFSET;
    uint32_t size   = 0;
};

/// Light-weight in-memory representation of the WSI file mapped tile data.
struct IFE_EXPORT TileTable {
    using Layer  = std::vector<TileEntry>;
    using Layers = std::vector<Layer>;
    /// Greatest number of focal (Z) planes any one tile of a layer carries,
    /// one element per `extent.layers` entry; a given tile may carry fewer,
    /// and its stream is what says how many. Always at least one: a file
    /// written before 1.1 stores no plane count and reads back as
    /// single-plane rather than as zero.
    ///
    /// Held here, parallel to extent.layers, only because Iris::LayerExtent
    /// is defined in Iris-Headers rather than in this repository -- it is the
    /// natural home, and reserves the field for it (IrisTypes.hpp `zPlanes`).
    /// Fold this in and delete the vector once that field exists.
    using Planes = std::vector<uint16_t>;
    Encoding encoding = TILE_ENCODING_UNDEFINED;
    Format   format   = FORMAT_UNDEFINED;
    Layers   layers;
    Extent   extent;
    Planes   planes;
    /// Edge length in pixels of this slide's square tiles; 256 unless the file
    /// says otherwise, including for every file written before 1.1.
    uint16_t tileLength = 256;
};

/// Abstraction of non-tile and named associated images within the slide file.
struct IFE_EXPORT AssociatedImage {
    using Info = AssociatedImageInfo;
    Offset offset   = ::Iris::File::constants::NULL_OFFSET;
    Size   byteSize = 0;
    Info   info;
};

/// Label-image dictionary for associated images.
using AssociatedImages = std::unordered_map<std::string, AssociatedImage>;

/// On-slide annotation, by 24-bit identifier.
struct IFE_EXPORT Annotation {
    using Identifier = Iris::Annotation::Identifier;
    static constexpr uint32_t NULL_ID = 16777215U;

    using Type = AnnotationTypes;
    Offset   offset    = ::Iris::File::constants::NULL_OFFSET;
    Size     byteSize  = 0;
    Type     type      = ANNOTATION_UNDEFINED;
    float    xLocation = 0.f;
    float    yLocation = 0.f;
    float    xSize     = 0.f;
    float    ySize     = 0.f;
    uint32_t width     = 0;
    uint32_t height    = 0;
    uint32_t parent    = 0;

    // MSVC's <unordered_map> instantiates pair::operator== as part of the
    // Annotations map's class instantiation (GCC/Clang defer it until the
    // map is actually compared), so the value type must be equality-
    // comparable even when the map is never compared. Defaulted: every
    // member is a scalar with the natural equality.
    bool operator==(const Annotation&) const = default;
};

struct IFE_EXPORT AnnotationGroup {
    Offset   offset = ::Iris::File::constants::NULL_OFFSET;
    uint32_t number = 0;
    Size     byteSize() { return number * 3; }
};

struct IFE_EXPORT Annotations : public std::unordered_map<Annotation::Identifier, Annotation> {
    using Groups = std::unordered_map<std::string, AnnotationGroup>;
    Groups groups;
};

struct AttributeNode;
/// A complete attribute structure: what one ATTRIBUTES block carries.
using AttributeSet = std::vector<AttributeNode>;

/// One attribute, with the value's structure preserved.
///
/// IrisSlide::Metadata::attributes is a flat map of string to string, so a
/// value that is a sequence of nested attribute sets has nowhere to go in it.
/// The alternative to carrying the tree here would be flattening it back into
/// path-shaped keys — which is the convention the nested wire format exists to
/// replace, so reintroducing it at the abstraction boundary would give the
/// change away for nothing.
struct IFE_EXPORT AttributeNode {
    /// The attribute key. ASCII, or a four-byte DICOM tag.
    std::string   key;
    /// The value's text, when this is not a sequence.
    std::u8string value;
    /// One entry per sequence item, each item a complete attribute set — the
    /// shape of a DICOM sequence, whose items are each a data set.
    std::vector<AttributeSet> items;
    /// Whether the value is a sequence. Stated rather than inferred from
    /// `items` being empty: a sequence of no items is legal and is not the
    /// same thing as a text value of length zero.
    bool          nested = false;
};

/// In-memory abstraction of the Iris file structure.
struct IFE_EXPORT File {
    Header           header;
    TileTable        tileTable;
    AssociatedImages images;
    Annotations      annotations;
    Metadata         metadata;
    /// The attribute structure as the file carries it, nesting included.
    ///
    /// The complete picture; Metadata::attributes carries the top-level text
    /// values as well, flat, for callers that want the map they always had.
    /// Empty when the file encodes no attributes at all.
    ///
    /// Held on File rather than on Metadata beside the flat map for the same
    /// reason clinicalOffset is: IrisSlide::Metadata is defined in
    /// Iris-Headers rather than in this repository. Move it there when that
    /// header gains the field.
    AttributeSet     attributeTree;
    /// Byte range of the clinical metadata stream, NULL_OFFSET when absent.
    ///
    /// A range rather than a copy, unlike Metadata::ICC_profile. A colour
    /// profile is a few kilobytes; this is a whole resource graph and can be
    /// megabytes, and lifting payloads into the abstraction is the one thing
    /// this abstraction exists not to do. Read it with Iris::File::Window, or hand
    /// base + clinicalOffset straight to the reader for whatever format the
    /// stream's leading bytes identify.
    ///
    /// This is the only member here that carries identity. Laboratory metadata
    /// is key-value and lives in Metadata::attributes; de-identifying a slide
    /// drops this stream alone and leaves that untouched.
    ///
    /// Held on File rather than on Metadata beside ICC_profile only because
    /// IrisSlide::Metadata is defined in Iris-Headers rather than in this
    /// repository. Move it there when that header gains the field.
    Offset           clinicalOffset = ::Iris::File::constants::NULL_OFFSET;
    Size             clinicalSize   = 0;
    /// Which parser the clinical stream needs. Declared by the file rather
    /// than sniffed from the bytes; undefined when no stream is present.
    /// A `clinical_encodings` value, held as its underlying type rather than
    /// as Iris::File::constants::ClinicalEncodings. Naming the generated enum here
    /// would put it in the exported ABI -- and with it every
    /// std::optional<ClinicalEncodings> instantiation the runtime makes --
    /// which decision 4.0-D keeps out. Zero is CLINICAL_UNDEFINED.
    uint8_t          clinicalEncoding = 0;
    /// Microns between adjacent focal planes of a Z-stacked tile; zero when
    /// the slide is not Z-stacked or the spacing was not recorded.
    float            micronsPerPlane = 0.f;
};

// The file-map value types (MapEntryType, GapClass/Gap, FileMapEntry,
// FileMap, ProducerFailure(Kind)) and generate_file_map live in
// "IFE_Recovery.hpp", with the recovery engine. This header is the READ
// surface only: a consumer that opens a slide includes it alone.

}  // namespace Abstraction
}  // namespace Iris::File

// =====================================================================
// GLOBAL C-STYLE ALIASES — the READ tier
// =====================================================================
// Inside the namespace every type carries its plain C++ name; these
// IFE_-prefixed names are that type's *global* spelling, for a consumer that
// does not want to qualify with Iris::File:: on every line. The IFE_ prefix is
// the namespace spelled out — the same convention FastFHIR's FF_ aliases use
// (FastFHIR's include/FastFHIR.hpp). Alias only: nothing here renames a
// namespaced symbol, so existing consumers (Iris-Slide) are unaffected.
//
// The file-map aliases (FileMap, MapEntryType, Gap, ...) live in
// "IFE_Recovery.hpp" beside those types.
//
// Freeze: tests/ife_api_contract_tests.cpp asserts each of these resolves to
// its namespaced type, so a rename on either side fails that build.
using IFE_FileAccessInfo      = Iris::File::FileAccessInfo;
using IFE_File                = Iris::File::Abstraction::File;
using IFE_TileTable           = Iris::File::Abstraction::TileTable;
using IFE_TileEntry           = Iris::File::Abstraction::TileEntry;
using IFE_Header              = Iris::File::Abstraction::Header;
using IFE_AssociatedImage     = Iris::File::Abstraction::AssociatedImage;
using IFE_AssociatedImages    = Iris::File::Abstraction::AssociatedImages;
using IFE_Annotation          = Iris::File::Abstraction::Annotation;
using IFE_Annotations         = Iris::File::Abstraction::Annotations;
using IFE_AttributeNode       = Iris::File::Abstraction::AttributeNode;
using IFE_AttributeSet        = Iris::File::Abstraction::AttributeSet;

#endif  // IRIS_FILE_EXTENSION_HPP
