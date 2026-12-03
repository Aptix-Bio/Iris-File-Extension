/**
 * @file IFE_CipherStreams.hpp
 * @brief The one reading of the codec cipher's payloads: a VQ index stream
 *        sliced into its rANS lanes (spec, Cipher Stream Offsets Array), a
 *        codebook checked as K x D values, and entropy tables sliced into their
 *        rows (spec, Cipher Codebook, Cipher Entropy Tables). Private.
 *
 * The validator checks with it, the Parser hands out lanes, values and rows
 * with it, and the Builder lays a stream down by its lane rule, so the three
 * agree on the layout by construction. IFE slices the payloads and never
 * decodes them: what a lane's bytes decode to is the codec's business
 * (CLAUDE.md, "Tile stream contents are not this library's business").
 */
#ifndef IFE_CipherStreams_hpp
#define IFE_CipherStreams_hpp

#include "IFE_Blocks.hpp"
#include "IFE_Bytes.hpp"

#include <cstdint>
#include <sstream>
#include <span>
#include <string>
#include <type_traits>

namespace Iris::File::cipher_streams {

/// A lane under the 32-bit state with 16-bit refills (decided 2026-12-02): a
/// u32 initial state, then whole u16 refills.
inline constexpr std::uint32_t RANS_STATE_BYTES  = 4;
inline constexpr std::uint32_t RANS_REFILL_BYTES = 2;
/// A lane's state never falls below 2^16 between cells, since each refill
/// restores it, so its initial state is at least this (spec, VQ index streams).
inline constexpr std::uint32_t RANS_STATE_LOWER_BOUND = 1u << 16;
/// LANES is a u8, so a stream has at most this many lanes.
inline constexpr std::uint32_t MAX_LANES = 255;
/// The LANES byte that opens a VQ index stream.
inline constexpr std::uint32_t LANES_BYTES = 1;
/// Each lane's LENGTHS entry is a u32.
inline constexpr std::uint32_t LENGTH_BYTES = 4;
/// A cipher stream offsets entry's SIZE is a u24, so a stream is at most this.
inline constexpr std::uint64_t MAX_STREAM_SIZE = 0xFFFFFF;

/// The entropy tables' payload: a u32 symbol count for each row, then every
/// row's u16 frequencies (spec, Cipher Entropy Tables).
inline constexpr std::uint32_t TABLE_SYMBOL_COUNT_BYTES = 4;
inline constexpr std::uint32_t TABLE_FREQUENCY_BYTES    = 2;
/// PRECISION's range: a row's frequencies sum to 2^PRECISION, and each is a
/// u16 of at least 1 (spec, Cipher Entropy Tables, conformance).
inline constexpr std::uint64_t MIN_PRECISION = 1;
inline constexpr std::uint64_t MAX_PRECISION = 16;
/// ROWS is a u16.
inline constexpr std::uint64_t MAX_ROWS = 0xFFFF;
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

// RTM Cipher_01 (the validator, the Parser), Cipher_02 (the Builder)
/// Why @p run bytes cannot be one lane's run, or nullptr.
[[nodiscard]] inline const char* lane_run_error(std::uint64_t run) noexcept {
    if (run < RANS_STATE_BYTES) return "shorter than its 4-byte initial state";
    if ((run - RANS_STATE_BYTES) % RANS_REFILL_BYTES != 0)
        return "not a whole number of 16-bit refills after its 4-byte state";
    return nullptr;
}

// RTM Cipher_01 (the validator, the Parser), Cipher_02 (the Builder)
/// Why a lane whose run starts with @p state cannot be decoded, or nullptr.
[[nodiscard]] inline const char* lane_state_error(std::uint32_t state) noexcept {
    return state < RANS_STATE_LOWER_BOUND ? "below 2^16" : nullptr;
}

// RTM Cipher_01 (the validator), Cipher_02 (the Parser)
/// Slice @p stream, a VQ index stream (LANES u8, LENGTHS u32 for each lane,
/// then the runs), into its lanes. Sets @p count to LANES and writes each
/// lane's span into @p lanes while it has room; a caller that only checks
/// passes no room. Returns why the stream is not sliced as its lanes say, or
/// an empty string.
[[nodiscard]] inline std::string slice_vq_lanes(std::span<const BYTE> stream,
                                                std::span<std::span<const BYTE>> lanes,
                                                std::uint8_t& count) {
    count = 0;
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
    for (std::uint32_t l = 0; l < lane_count; ++l) {
        const std::uint32_t run = run_of(l);
        if (const char* why = lane_run_error(run))
            return "lane " + std::to_string(l) + " is " + std::to_string(run) + " bytes, " + why;
        needed += run;
    }
    if (needed != stream.size())
        return "is " + std::to_string(stream.size()) + " bytes where its lanes need " + std::to_string(needed);
    // Every run now lies inside the stream and holds its 4-byte state.
    std::size_t state_at = static_cast<std::size_t>(header);
    for (std::uint32_t l = 0; l < lane_count; ++l) {
        const std::uint32_t state = ::Iris::File::load<std::uint32_t>(stream.data() + state_at);
        if (const char* why = lane_state_error(state))
            return "lane " + std::to_string(l) + " has initial state " + std::to_string(state) + ", " + why;
        state_at += run_of(l);
    }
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
/// Why a codebook of @p dtype and @p scale, whose entry 0 is @p entry0, breaks
/// the specification, or an empty string. Entry 0 is what a NULL_TILE stream's
/// cells take, so it is all zero; SCALE multiplies CODEBOOK_INT8 values alone,
/// so any other DTYPE has SCALE 1.0 (spec, Cipher Codebook).
[[nodiscard]] inline std::string codebook_values_error(constants::CodebookDtypes dtype, float scale,
                                                       std::span<const BYTE> entry0) {
    for (std::size_t i = 0; i < entry0.size(); ++i)
        if (entry0[i] != 0)
            return "codebook entry 0 holds " + std::to_string(unsigned{entry0[i]}) + " at byte " +
                   std::to_string(i) + "; entry 0 is all zero";
    if (dtype == constants::CodebookDtypes::CODEBOOK_INT8 || scale == 1.0f) return {};
    std::ostringstream text;
    text << scale;
    return "codebook SCALE " + text.str() + " where DTYPE " + std::to_string(static_cast<unsigned>(dtype)) +
           " needs 1.0";
}

// RTM Cipher_01 (the validator), Cipher_02 (the Parser)
/// Why a codebook cannot be read as K entries of D values, or an empty string.
/// Preconditions: the block validated, so its COUNT lies inside the file.
[[nodiscard]] inline std::string codebook_error(const blocks::CIPHER_CODEBOOK& book, const std::string& name) {
    namespace k = ::Iris::File::constants;
    const std::uint64_t K     = book.k().value_or(0);
    const std::uint64_t D     = book.d().value_or(0);
    const auto          dtype = book.dtype().value_or(k::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED);
    const std::uint64_t width = codebook_value_bytes(dtype);
    if (K < 2 || D < 1 || width == 0)
        return name + "'s codebook has K " + std::to_string(K) + ", D " + std::to_string(D) + " and DTYPE " +
               std::to_string(static_cast<unsigned>(dtype));
    if (book.count() != K * D * width)
        return name + "'s codebook holds " + std::to_string(book.count()) + " bytes where K x D needs " +
               std::to_string(K * D * width);
    const ByteSpan values = book.bytes();
    const std::string why = codebook_values_error(dtype, book.scale().value_or(0.0f),
                                                  std::span<const BYTE>(values.data, D * width));
    return why.empty() ? why : name + "'s " + why;
}

// RTM Cipher_01 (the validator), Cipher_02 (the Parser)
/// Why entropy tables are not ROWS probability distributions, or an empty
/// string: the symbol counts lie inside COUNT, each row holds at least two
/// symbols, COUNT is exactly the counts and the frequencies, every frequency is
/// at least 1 and each row sums to 2^PRECISION. Writes row r's frequencies, a
/// little-endian u16 for each symbol, into @p rows[r] while it has room; a
/// caller that wants row 0 alone, as a VQ index stream does, makes room for one.
/// Preconditions: the block validated, so its COUNT lies inside the file.
[[nodiscard]] inline std::string entropy_tables_error(const blocks::CIPHER_ENTROPY_TABLES& tables,
                                                      const std::string& name,
                                                      std::span<std::span<const BYTE>> rows) {
    const std::uint64_t precision = tables.precision().value_or(0);
    const std::uint64_t row_count = tables.rows().value_or(0);
    if (precision < MIN_PRECISION || precision > MAX_PRECISION || row_count < 1)
        return name + "'s entropy tables have PRECISION " + std::to_string(precision) + " and ROWS " +
               std::to_string(row_count);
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
        if (r < rows.size()) rows[r] = {frequency, std::size_t{TABLE_FREQUENCY_BYTES} * symbols};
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
