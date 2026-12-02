/**
 * @file IFE_CipherStreams.hpp
 * @brief The one slicing of a VQ index stream into its rANS lanes (spec,
 *        Cipher Stream Offsets Array). Private.
 *
 * The validator checks a stream with it, the Parser hands out the lanes with
 * it and the Builder lays a stream down by its lane rule, so the three agree
 * on the layout by construction. IFE slices the lanes and never decodes them:
 * what a lane's bytes decode to is the codec's business (CLAUDE.md, "Tile
 * stream contents are not this library's business").
 */
#ifndef IFE_CipherStreams_hpp
#define IFE_CipherStreams_hpp

#include "IFE_Bytes.hpp"

#include <cstdint>
#include <span>
#include <string>

namespace Iris::File::cipher_streams {

/// A lane under the 32-bit state with 16-bit refills (decided 2026-12-02): a
/// u32 initial state, then whole u16 refills.
inline constexpr std::uint32_t RANS_STATE_BYTES  = 4;
inline constexpr std::uint32_t RANS_REFILL_BYTES = 2;
/// LANES is a u8, so a stream has at most this many lanes.
inline constexpr std::uint32_t MAX_LANES = 255;
/// Each lane's LENGTHS entry is a u32.
inline constexpr std::uint32_t LENGTH_BYTES = 4;

/// The entropy tables' payload: a u32 symbol count for each row, then every
/// row's u16 frequencies (spec, Cipher Entropy Tables).
inline constexpr std::uint32_t TABLE_SYMBOL_COUNT_BYTES = 4;
inline constexpr std::uint32_t TABLE_FREQUENCY_BYTES    = 2;

/// MODEL_CONTRACT_RGB_CORRECTIONS works on cells of 4x4 pixels, each of red,
/// green and blue: a cell's edge, and its values, which a codebook entry under
/// CODEBOOK_ROLE_ADDED_AFTER_MODEL corrects one for one (spec, Model contract
/// RGB corrections).
inline constexpr std::uint32_t RGB_CORRECTIONS_CELL_EDGE   = 4;
inline constexpr std::uint32_t RGB_CORRECTIONS_CELL_VALUES = 48;

/// Why @p run bytes cannot be one lane's run, or nullptr.
[[nodiscard]] inline const char* lane_run_error(std::uint64_t run) noexcept {
    if (run < RANS_STATE_BYTES) return "shorter than its 4-byte initial state";
    if ((run - RANS_STATE_BYTES) % RANS_REFILL_BYTES != 0)
        return "not a whole number of 16-bit refills after its 4-byte state";
    return nullptr;
}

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
    const std::uint64_t header = 1 + std::uint64_t{LENGTH_BYTES} * lane_count;
    if (stream.size() < header)
        return "is " + std::to_string(stream.size()) + " bytes, short of its " + std::to_string(header) +
               "-byte lane header";
    const auto run_of = [&stream](std::uint32_t l) {
        return ::Iris::File::load<std::uint32_t>(stream.data() + 1 + std::size_t{LENGTH_BYTES} * l);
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
    std::size_t at = static_cast<std::size_t>(header);
    for (std::uint32_t l = 0; l < lane_count && l < lanes.size(); ++l) {
        lanes[l] = stream.subspan(at, run_of(l));
        at += run_of(l);
    }
    count = static_cast<std::uint8_t>(lane_count);
    return {};
}

}  // namespace Iris::File::cipher_streams

#endif  // IFE_CipherStreams_hpp
