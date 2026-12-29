#ifndef POCOLOG_CPP_RETIME_HPP
#define POCOLOG_CPP_RETIME_HPP

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace pocolog_cpp
{
    /** Options of retime() */
    struct RetimeOptions
    {
        /** Streams to retime. Empty: every stream whose type has a base::Time
         * field called 'time' at offset 0 */
        std::set<std::string> streams;
        /** Percentile of (write time - own time) used as the stream's normal
         * write delay */
        double delay_percentile = 5;
        /** If true, a stream whose own time goes back is retimed anyway, and
         * each new write time is clamped to be no earlier than the previous one
         * of the stream. If false (default) such a stream keeps its write times */
        bool clamp = false;
    };

    /** What retime() did with one stream */
    struct RetimeStreamReport
    {
        std::string name;
        std::string type_name;
        uint64_t samples = 0;
        /** The type has a base::Time 'time' field at offset 0 */
        bool has_time_field = false;
        bool selected = false;
        bool retimed = false;
        /** Why a selected stream was not retimed, empty otherwise */
        std::string reason;
        /** Number of samples whose own time is earlier than the previous one */
        uint64_t own_time_back_steps = 0;
        /** Number of compressed samples (their own time cannot be read) */
        uint64_t compressed = 0;
        /** Normal write delay, in microseconds */
        int64_t delay_us = 0;
        /** new write time - old write time, in microseconds */
        int64_t shift_min_us = 0;
        int64_t shift_median_us = 0;
        int64_t shift_max_us = 0;
        /** Number of samples moved by the clamp */
        uint64_t clamped = 0;
    };

    struct RetimeReport
    {
        uint64_t blocks = 0;
        uint64_t data_blocks = 0;
        std::vector<RetimeStreamReport> streams;
    };

    /** Writes a copy of the pocolog file @a input to @a output in which the
     * write time (realtime) of every sample of the retimed streams is replaced by
     * the sample's own time (its 'time' field) plus the stream's normal write
     * delay. Nothing else changes: block order, logical times, declarations and
     * payloads are copied byte for byte.
     *
     * Rock's logger stamps samples with the time they reach the file. When the
     * logger falls behind, it writes samples in bursts, and a replay, which
     * orders by the write time, then gives them late. This puts them back.
     *
     * @throws std::runtime_error on a malformed input or a write error
     */
    RetimeReport retime(std::string const& input, std::string const& output,
                        RetimeOptions const& options);
}

#endif
