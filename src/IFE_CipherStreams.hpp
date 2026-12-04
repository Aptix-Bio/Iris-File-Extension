/**
 * @file IFE_CipherStreams.hpp
 * @brief The one reading of the codec cipher's payloads: a VQ index stream
 *        sliced into its lanes (spec, Cipher Stream Offsets Array), a
 *        codebook checked as K x D values, and entropy tables sliced into their
 *        rows (spec, Cipher Codebook, Cipher Entropy Tables). Private.
 *
 * The validator checks with it, the Parser hands out lanes, values and rows
 * with it, and the Builder lays a stream down by its framing, so the three
 * agree on the layout by construction. IFE slices the payloads and never
 * decodes them: what a lane's bytes decode to, the rANS coder's own rules among
 * it, is the decoder's business, which configures itself from the coder's
 * parameters the specification names (R-10.20.22; DESIGN_NOTES.md, "Tile stream
 * contents are not this library's business").
 */
#ifndef IFE_CipherStreams_hpp
#define IFE_CipherStreams_hpp

#include "IFE_Blocks.hpp"
#include "IFE_Bytes.hpp"

#include <cstdint>
#include <limits>
#include <sstream>
#include <span>
#include <string>
#include <type_traits>

namespace Iris::File::cipher_streams {

/// LANES is a u8, so a stream has at most this many lanes.
inline constexpr std::uint32_t MAX_LANES = std::numeric_limits<std::uint8_t>::max();
/// The LANES byte that opens a VQ index stream.
inline constexpr std::uint32_t LANES_BYTES = sizeof(std::uint8_t);
/// Each lane's LENGTHS entry is a u32.
inline constexpr std::uint32_t LENGTH_BYTES = sizeof(std::uint32_t);
/// A cipher stream offsets entry's SIZE is a u24, so a stream is at most this.
inline constexpr std::uint64_t MAX_STREAM_SIZE = U24_MAX;

/// The entropy tables' payload: a u32 symbol count for each row, then every
/// row's u16 frequencies (spec, Cipher Entropy Tables).
inline constexpr std::uint32_t TABLE_SYMBOL_COUNT_BYTES = 4;
inline constexpr std::uint32_t TABLE_FREQUENCY_BYTES    = 2;
/// PRECISION's range: a row's frequencies sum to 2^PRECISION, and each is a
/// u16 of at least 1 (spec, Cipher Entropy Tables, conformance).
inline constexpr std::uint64_t MIN_PRECISION = 1;
inline constexpr std::uint64_t MAX_PRECISION = 16;
// The couplings the specification states between the rANS coder's parameters
// (VQ index streams): the bound is 2^(S - R), and a table's PRECISION fits both
// R and S - R, so one word read after a cell restores the bound.
static_assert(constants::RANS_STATE_LOWER_BOUND ==
              std::uint64_t{1} << (constants::RANS_STATE_BITS - constants::RANS_REFILL_BITS));
static_assert(MAX_PRECISION <= constants::RANS_REFILL_BITS &&
              MAX_PRECISION <= constants::RANS_STATE_BITS - constants::RANS_REFILL_BITS);
/// ROWS is a u16.
inline constexpr std::uint64_t MAX_ROWS = std::numeric_limits<decltype(blocks::CipherEntropyTablesCreateInfo::ROWS)>::max();
/// A row codes at least this many symbols.
inline constexpr std::uint64_t MIN_SYMBOLS = 2;

/// MODEL_CONTRACT_RGB_CORRECTIONS works on cells of 4x4 pixels, each of red,
/// green and blue: a cell's edge, and its values, which a codebook entry under
/// CODEBOOK_ROLE_ADDED_AFTER_MODEL corrects one for one (spec, Model contract
/// RGB corrections).
inline constexpr std::uint32_t RGB_CORRECTIONS_CELL_EDGE   = 4;
inline constexpr std::uint32_t RGB_CORRECTIONS_CELL_VALUES = 48;

// RTM Cipher_01 (the validator), Cipher_02 (the Builder)
/// Whether a codebook of @p d values an entry, in @p role, breaks its model's
/// @p contract: under MODEL_CONTRACT_RGB_CORRECTIONS an entry added after the
/// model corrects one cell, so it holds RGB_CORRECTIONS_CELL_VALUES.
[[nodiscard]] inline bool codebook_breaks_contract(constants::ModelContracts contract, constants::CodebookRoles role,
                                                   std::uint64_t d) noexcept {
    return contract == constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS &&
           role == constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL && d != RGB_CORRECTIONS_CELL_VALUES;
}

// RTM Cipher_01 (the validator), Cipher_02 (the Builder)
/// Why row @p row of @p symbols frequencies is no probability distribution at
/// @p precision, or an empty string: every frequency at least 1, and the row
/// summing to 2^precision. @p frequency_of gives symbol s's frequency, so the
/// validator reads the file's bytes and the Builder its caller's values with
/// one rule.
template <class FrequencyOf>
    requires std::is_invocable_r_v<std::uint16_t, FrequencyOf, std::uint64_t>
[[nodiscard]] std::string row_frequencies_error(std::uint64_t precision, std::uint64_t row, std::uint64_t symbols,
                                                FrequencyOf frequency_of) {
    std::uint64_t sum = 0;
    for (std::uint64_t s = 0; s < symbols; ++s) {
        const std::uint16_t f = frequency_of(s);
        if (f == 0)
            return "give symbol " + std::to_string(s) + " of row " + std::to_string(row) + " a frequency of 0";
        sum += f;
    }
    if (sum == (std::uint64_t{1} << precision)) return {};
    return "row " + std::to_string(row) + " sums to " + std::to_string(sum) + " where PRECISION " +
           std::to_string(precision) + " needs " + std::to_string(std::uint64_t{1} << precision);
}

// RTM Cipher_01 (the validator), Cipher_02 (the Parser)
/// Slice @p stream, a VQ index stream (LANES u8, LENGTHS u32 for each lane,
/// then the runs), into its lanes. On success sets @p count to LANES and
/// writes each lane's span into @p lanes while it has room; a caller that only
/// checks passes no room. On failure writes neither. Returns why the stream is
/// not sliced as its lanes say, or an empty string.
[[nodiscard]] inline std::string slice_vq_lanes(std::span<const BYTE> stream,
                                                std::span<std::span<const BYTE>> lanes,
                                                std::uint8_t& count) {
    if (stream.empty()) return "holds no LANES byte";
    const std::uint32_t lane_count = stream[0];
    if (lane_count < 1) return "declares 0 lanes";
    const std::uint64_t header = LANES_BYTES + std::uint64_t{LENGTH_BYTES} * lane_count;
    if (stream.size() < header)
        return "is " + std::to_string(stream.size()) + " bytes, short of its " + std::to_string(header) +
               "-byte lane header";
    const auto run_of = [&stream](std::uint32_t l) {
        return ::Iris::File::load<std::uint32_t>(stream.data() + LANES_BYTES + std::size_t{LENGTH_BYTES} * l);
    };
    // The total first, in 64 bits (255 lanes of a u32 each cannot wrap it), so
    // no lane is sliced until every run is known to lie inside the stream.
    std::uint64_t needed = header;
    for (std::uint32_t l = 0; l < lane_count; ++l) needed += run_of(l);
    if (needed != stream.size())
        return "is " + std::to_string(stream.size()) + " bytes where its lanes need " + std::to_string(needed);
    std::size_t at = static_cast<std::size_t>(header);
    for (std::uint32_t l = 0; l < lane_count && l < lanes.size(); ++l) {
        lanes[l] = stream.subspan(at, run_of(l));
        at += run_of(l);
    }
    count = static_cast<std::uint8_t>(lane_count);
    return {};
}

// RTM Cipher_01 (the validator, the Parser), Cipher_02 (the Builder)
/// The bytes one codebook value of @p dtype takes, or 0 for a DTYPE this
/// version does not define. A switch with no default, so a new member is a
/// compiler diagnostic here.
[[nodiscard]] inline std::uint64_t codebook_value_bytes(constants::CodebookDtypes dtype) noexcept {
    switch (dtype) {
        case constants::CodebookDtypes::CODEBOOK_INT8:            return 1;
        case constants::CodebookDtypes::CODEBOOK_FP16:            return 2;
        case constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED: break;
    }
    return 0;
}

// RTM Cipher_01 (the validator, the Parser), Cipher_02 (the Builder)
/// Why a codebook of @p dtype and @p multiplier, whose entry 0 is @p entry0, breaks
/// the specification, or an empty string. Entry 0 is what a NULL_TILE stream's
/// cells take, so it is all zero; MULTIPLIER multiplies CODEBOOK_INT8 values alone,
/// so any other DTYPE has MULTIPLIER 1.0 (spec, Cipher Codebook).
[[nodiscard]] inline std::string codebook_values_error(constants::CodebookDtypes dtype, float multiplier,
                                                       std::span<const BYTE> entry0) {
    for (std::size_t i = 0; i < entry0.size(); ++i)
        if (entry0[i] != 0)
            return "codebook entry 0 holds " + std::to_string(unsigned{entry0[i]}) + " at byte " +
                   std::to_string(i) + "; entry 0 is all zero";
    if (dtype == constants::CodebookDtypes::CODEBOOK_INT8 || multiplier == 1.0f) return {};
    std::ostringstream text;
    text << multiplier;
    return "codebook MULTIPLIER " + text.str() + " where DTYPE " + std::to_string(static_cast<unsigned>(dtype)) +
           " needs 1.0";
}

// RTM Cipher_01 (the validator, the Parser), Cipher_02 (the Builder)
/// Why a codebook of @p K entries of @p D values of @p dtype, multiplied by
/// @p multiplier and stored as @p values, breaks the specification, or an empty
/// string: a DTYPE this version defines, at least two entries of at least one
/// value, K x D values stored, then codebook_values_error's rules. The
/// validator and the Parser pass the block's fields and the Builder its
/// caller's, so the three apply one rule.
[[nodiscard]] inline std::string codebook_shape_error(std::uint64_t K, std::uint64_t D, constants::CodebookDtypes dtype,
                                                      float multiplier, std::span<const BYTE> values) {
    const std::uint64_t width = codebook_value_bytes(dtype);
    if (width == 0) return "codebook DTYPE " + std::to_string(static_cast<unsigned>(dtype)) + " is undefined";
    if (K < 2 || D < 1) return "codebook has K " + std::to_string(K) + " and D " + std::to_string(D);
    if (values.size() != K * D * width)
        return "codebook holds " + std::to_string(values.size()) + " bytes where K x D needs " +
               std::to_string(K * D * width);
    return codebook_values_error(dtype, multiplier, values.first(static_cast<std::size_t>(D * width)));
}

// RTM Cipher_01 (the validator), Cipher_02 (the Parser)
/// Why a codebook cannot be read as K entries of D values, or an empty string.
/// Preconditions: the block validated, so its COUNT lies inside the file.
[[nodiscard]] inline std::string codebook_error(const blocks::CIPHER_CODEBOOK& book, const std::string& name) {
    const ByteSpan values = book.bytes();
    const std::string why =
        codebook_shape_error(book.k().value_or(0), book.d().value_or(0),
                             book.dtype().value_or(constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED),
                             book.multiplier().value_or(0.0f), std::span<const BYTE>(values.data, values.size));
    return why.empty() ? why : name + "'s " + why;
}

// RTM Cipher_01 (the validator, the Parser), Cipher_02 (the Builder)
/// Why entropy tables of @p rows rows at @p precision break the
/// specification's ranges, or an empty string: PRECISION from MIN_PRECISION to
/// MAX_PRECISION, and at least one row. The Builder also bounds its rows by
/// MAX_ROWS, which the file's u16 ROWS cannot pass.
[[nodiscard]] inline std::string table_shape_error(std::uint64_t precision, std::uint64_t rows) {
    if (precision >= MIN_PRECISION && precision <= MAX_PRECISION && rows >= 1) return {};
    return "entropy tables have PRECISION " + std::to_string(precision) + " and ROWS " + std::to_string(rows);
}

// RTM Cipher_01 (the validator), Cipher_02 (the Parser)
/// Why entropy tables are not ROWS probability distributions, or an empty
/// string: the symbol counts lie inside COUNT, each row holds at least two
/// symbols, COUNT is exactly the counts and the frequencies, every frequency is
/// at least 1 and each row sums to 2^PRECISION.
/// Preconditions: the block validated, so its COUNT lies inside the file.
[[nodiscard]] inline std::string entropy_tables_error(const blocks::CIPHER_ENTROPY_TABLES& tables,
                                                      const std::string& name) {
    const std::uint64_t precision = tables.precision().value_or(0);
    const std::uint64_t row_count = tables.rows().value_or(0);
    const std::string   shape     = table_shape_error(precision, row_count);
    if (!shape.empty()) return name + "'s " + shape;
    const ::Iris::File::ByteSpan run    = tables.bytes();
    const std::uint64_t          counts = row_count * TABLE_SYMBOL_COUNT_BYTES;
    if (run.size < counts)
        return name + "'s entropy tables hold " + std::to_string(run.size) +
               " bytes, short of the symbol counts of their " + std::to_string(row_count) + " rows";
    const auto symbols_of = [&run](std::uint64_t r) {
        return ::Iris::File::load<std::uint32_t>(run.data + TABLE_SYMBOL_COUNT_BYTES * r);
    };
    // Every count first, in 64 bits (65,535 rows of a u32 each cannot wrap it),
    // so no frequency is read until the whole layout is known to fit COUNT.
    std::uint64_t need = counts;
    for (std::uint64_t r = 0; r < row_count; ++r) {
        const std::uint32_t symbols = symbols_of(r);
        if (symbols < MIN_SYMBOLS)
            return name + "'s entropy tables' row " + std::to_string(r) + " has " + std::to_string(symbols) +
                   (symbols == 1 ? " symbol" : " symbols") + ", where a row needs at least " +
                   std::to_string(MIN_SYMBOLS);
        need += std::uint64_t{TABLE_FREQUENCY_BYTES} * symbols;
    }
    if (need != run.size)
        return name + "'s entropy tables hold " + std::to_string(run.size) + " bytes where their rows need " +
               std::to_string(need);
    const BYTE* frequency = run.data + counts;
    for (std::uint64_t r = 0; r < row_count; ++r) {
        const std::uint32_t symbols = symbols_of(r);
        const std::string why = row_frequencies_error(precision, r, symbols, [frequency](std::uint64_t s) {
            return ::Iris::File::load<std::uint16_t>(frequency + TABLE_FREQUENCY_BYTES * s);
        });
        if (!why.empty()) return name + "'s entropy tables " + why;
        frequency += std::uint64_t{TABLE_FREQUENCY_BYTES} * symbols;
    }
    return {};
}

}  // namespace Iris::File::cipher_streams

#endif  // IFE_CipherStreams_hpp
