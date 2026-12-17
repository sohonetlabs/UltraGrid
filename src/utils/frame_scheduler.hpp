/**
 * @file   utils/frame_scheduler.hpp
 * @brief  Hand-off times for received video frames, from their senders' capture timestamps.
 */

#ifndef UTILS_FRAME_SCHEDULER_HPP_8C2D4E1F_7A36_4B95_B0E8_3F6A9C1D5E72
#define UTILS_FRAME_SCHEDULER_HPP_8C2D4E1F_7A36_4B95_B0E8_3F6A9C1D5E72

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

#include "utils/media_time.h"

/**
 * Maps the sender's capture clock onto the receiver's raw clock, so each frame is handed off a
 * fixed time after capture. The mapping is slewed so that the latest-decoded frames of each window,
 * bar a few outliers, are handed off `depth` frame times after they were decoded. It is stepped
 * earlier only to clear a decode backlog just after anchoring, or to keep lead within what the
 * decoded queue holds.
 * Times are in ns. Not thread-safe; owned by the display thread.
 */
class FrameScheduler {
public:
        enum class Anchor { NONE, FIRST_FRAME, NEW_SSRC, FRAME_RATE, TIMESTAMP_JUMP, LATE_FRAMES, DECODE_BACKLOG };

        struct Decision {
                bool hand_off;    ///< false: the frame is too late, drop it
                int64_t due_ns;   ///< when to hand off, never before the time the frame was popped
                Anchor anchored;  ///< why the schedule was (re)anchored on this frame, NONE if it wasn't
        };

        struct Stats {
                uint64_t frames = 0;
                uint64_t late_drops = 0;
                uint64_t missing = 0;
                uint64_t anchors = 0;
                uint64_t lead_limited = 0; ///< frames whose lead was cut to max_lead_ns()
                /// Lead is the time from a frame being decoded to its hand-off
                int64_t min_lead_ns = std::numeric_limits<int64_t>::max();
                int64_t max_lead_ns = std::numeric_limits<int64_t>::min();
                int64_t lead_sum_ns = 0;
                uint64_t lead_samples = 0;
                int64_t drift_ns = 0; ///< total nudge applied, positive delays the schedule
        };

        /// Longer than a sender encoder's latency swings, so a quiet spell barely pulls the schedule earlier
        static constexpr int64_t LEAD_WINDOW_NS = 60'000'000'000LL;
        /// Frames per window whose lead is ignored, so a one-off slow decode doesn't move the schedule
        static constexpr size_t LEAD_OUTLIERS = 2;
        static constexpr int64_t MAX_DRIFT_PPM = 100;
        static constexpr int64_t TIMESTAMP_JUMP_NS = 1'000'000'000LL;
        /// After an anchor, lead is ignored while a decoder's warm-up backlog drains, then measured for
        /// a window too short to mistake a sender's quiet spell for the backlog
        static constexpr int64_t SETTLE_DELAY_NS = 1'000'000'000LL;
        static constexpr int64_t SETTLE_WINDOW_NS = 1'000'000'000LL;
        /// The decoded queue is sized to hold this much lead; beyond it, it drops frames while they wait
        static constexpr int64_t MAX_LEAD_NS = 1'000'000'000LL;
        static constexpr int64_t MAX_LEAD_FRAMES = 32;
        /// Above any depth, so the cap never cuts into the target lead at low frame rates
        static constexpr int64_t MIN_LEAD_FRAMES = 8;

        static int64_t max_lead_frames(int64_t frame_time_ns)
        {
                return std::clamp((MAX_LEAD_NS + frame_time_ns - 1) / frame_time_ns, MIN_LEAD_FRAMES, MAX_LEAD_FRAMES);
        }

        static int64_t max_lead_ns(int64_t frame_time_ns) { return max_lead_frames(frame_time_ns) * frame_time_ns; }

        explicit FrameScheduler(int depth_frames) : depth(depth_frames) {}

        /**
         * @param now_ns   when the decoded frame was collected
         * @param ready_ns when the frame finished decoding
         */
        Decision schedule(int64_t now_ns, int64_t ready_ns, uint32_t rtp_ts, uint32_t ssrc, int64_t frame_time_ns)
        {
                Anchor reason = anchor_reason(ready_ns, rtp_ts, ssrc, frame_time_ns);
                if (reason != Anchor::NONE) {
                        return anchor(now_ns, ready_ns, rtp_ts, ssrc, frame_time_ns, reason);
                }

                int64_t stamp_gap = media_time_rtp90k_delta_ns(rtp_ts, last_ts);
                int64_t skipped = (stamp_gap + frame_time / 2) / frame_time - 1;
                if (skipped > 0) {
                        stats.missing += skipped;
                }
                last_ts = rtp_ts;
                last_ready = ready_ns;

                int64_t due = due_ref + media_time_rtp90k_delta_ns(rtp_ts, ts_ref) + drift_step();
                if (due - ready_ns > max_lead_ns(frame_time)) {
                        due = ready_ns + max_lead_ns(frame_time);
                        stats.lead_limited += 1;
                }
                Anchor stepped = Anchor::NONE;
                if (int64_t step = record_lead(ready_ns, due - ready_ns)) {
                        due += step;
                        stepped = Anchor::DECODE_BACKLOG;
                        stats.anchors += 1;
                        backlog_before_ns = now_ns;
                }
                ts_ref = rtp_ts;
                due_ref = due;

                if (due - now_ns < -frame_time / 2) {
                        // Frames queued before a backlog step are late by it; they are dropped, not re-anchored to
                        if (ready_ns <= backlog_before_ns) {
                                stats.late_drops += 1;
                                return { false, now_ns, stepped };
                        }
                        if (++consecutive_late > depth) {
                                return anchor(now_ns, ready_ns, rtp_ts, ssrc, frame_time_ns, Anchor::LATE_FRAMES);
                        }
                        stats.late_drops += 1;
                        return { false, now_ns, stepped };
                }
                consecutive_late = 0;
                stats.frames += 1;
                return { true, std::max(due, now_ns), stepped };
        }

        /// The anchored mapping, valid until the next call to schedule()
        std::optional<std::pair<uint32_t, int64_t>> reference() const
        {
                if (!anchored) {
                        return std::nullopt;
                }
                return std::make_pair(ts_ref, due_ref);
        }

        void reset() { anchored = false; }

        Stats take_stats()
        {
                Stats ret = stats;
                stats = Stats{};
                return ret;
        }

private:
        static std::array<int64_t, LEAD_OUTLIERS + 1> make_window_lowest()
        {
                std::array<int64_t, LEAD_OUTLIERS + 1> lowest{};
                lowest.fill(std::numeric_limits<int64_t>::max());
                return lowest;
        }

        Anchor anchor_reason(int64_t ready_ns, uint32_t rtp_ts, uint32_t ssrc, int64_t frame_time_ns) const
        {
                if (!anchored) {
                        return Anchor::FIRST_FRAME;
                }
                if (ssrc != last_ssrc) {
                        return Anchor::NEW_SSRC;
                }
                if (frame_time_ns != frame_time) {
                        return Anchor::FRAME_RATE;
                }
                int64_t stamp_gap = media_time_rtp90k_delta_ns(rtp_ts, last_ts);
                if (stamp_gap <= 0 || std::llabs(stamp_gap - (ready_ns - last_ready)) > TIMESTAMP_JUMP_NS) {
                        return Anchor::TIMESTAMP_JUMP;
                }
                return Anchor::NONE;
        }

        Decision anchor(int64_t now_ns, int64_t ready_ns, uint32_t rtp_ts, uint32_t ssrc, int64_t frame_time_ns,
                        Anchor reason)
        {
                anchored = true;
                frame_time = frame_time_ns;
                last_ssrc = ssrc;
                last_ts = ts_ref = rtp_ts;
                last_ready = ready_ns;
                due_ref = ready_ns + depth * frame_time;
                consecutive_late = 0;
                backlog_before_ns = std::numeric_limits<int64_t>::min();
                reset_window(ready_ns + SETTLE_DELAY_NS);
                settling = true;
                correction = 0;
                stats.anchors += 1;
                stats.frames += 1;
                // Left out of the window: its lead is the target by construction
                record_lead_stats(due_ref - ready_ns);
                return { true, std::max(due_ref, now_ns), reason };
        }

        void record_lead_stats(int64_t lead)
        {
                stats.min_lead_ns = std::min(stats.min_lead_ns, lead);
                stats.max_lead_ns = std::max(stats.max_lead_ns, lead);
                stats.lead_sum_ns += lead;
                stats.lead_samples += 1;
        }

        /// @returns a step to clear a decode backlog seen just after anchoring, 0 if none
        // Not stepped otherwise: a sender's latency swings vary more between windows than `depth` covers
        int64_t record_lead(int64_t ready_ns, int64_t lead)
        {
                record_lead_stats(lead);
                if (ready_ns < window_start) {
                        return 0;
                }
                window_frames += 1;
                if (lead < window_lowest.back()) {
                        window_lowest.back() = lead;
                        std::sort(window_lowest.begin(), window_lowest.end());
                }
                const int64_t window = settling ? std::max<int64_t>(SETTLE_WINDOW_NS, (LEAD_OUTLIERS + 1) * frame_time) : LEAD_WINDOW_NS;
                if (ready_ns - window_start < window) {
                        return 0;
                }
                const bool settled = std::exchange(settling, false);
                const bool enough = window_frames > LEAD_OUTLIERS;
                const int64_t error = depth * frame_time - window_lowest.back();
                reset_window(ready_ns);
                if (!enough) {
                        return 0;
                }
                if (settled && error < -frame_time) {
                        correction = 0;
                        return error;
                }
                correction = error;
                return 0;
        }

        void reset_window(int64_t ready_ns)
        {
                window_start = ready_ns;
                window_frames = 0;
                window_lowest.fill(std::numeric_limits<int64_t>::max());
        }

        /// Spreads the correction over frames, at most MAX_DRIFT_PPM of each frame time
        int64_t drift_step()
        {
                int64_t max_step = std::max<int64_t>(frame_time * MAX_DRIFT_PPM / 1'000'000, 1);
                int64_t step = std::clamp(correction, -max_step, max_step);
                correction -= step;
                stats.drift_ns += step;
                return step;
        }

        int depth;
        bool anchored = false;
        int64_t frame_time = 0;
        uint32_t last_ssrc = 0;
        uint32_t last_ts = 0;
        int64_t last_ready = 0;
        uint32_t ts_ref = 0;
        int64_t due_ref = 0;
        int consecutive_late = 0;
        bool settling = false; ///< in the first window after an anchor
        int64_t backlog_before_ns = std::numeric_limits<int64_t>::min(); ///< frames decoded by the last backlog step
        int64_t window_start = 0;
        size_t window_frames = 0;
        std::array<int64_t, LEAD_OUTLIERS + 1> window_lowest = make_window_lowest();
        int64_t correction = 0;
        Stats stats;
};

/**
 * Sender timestamps of frames in the async decoder, by the receiver's frame sequence number.
 * Written by the decompress thread, read by the display thread.
 */
class FrameTimestamps {
public:
        /// Well above the decoded queue (up to MAX_LEAD_FRAMES when scheduled) plus frames in flight in the codec
        static constexpr size_t CAPACITY = 128;

        struct Entry {
                uint32_t frame_seq;
                uint32_t rtp_ts;
                uint32_t ssrc;
        };

        void record(uint32_t frame_seq, uint32_t rtp_ts, uint32_t ssrc)
        {
                std::lock_guard<std::mutex> lk(lock);
                entries[frame_seq % entries.size()] = Entry{ frame_seq, rtp_ts, ssrc };
                valid[frame_seq % entries.size()] = true;
        }

        std::optional<Entry> find(uint32_t frame_seq) const
        {
                std::lock_guard<std::mutex> lk(lock);
                size_t idx = frame_seq % entries.size();
                if (!valid[idx] || entries[idx].frame_seq != frame_seq) {
                        return std::nullopt;
                }
                return entries[idx];
        }

private:
        mutable std::mutex lock;
        std::array<Entry, CAPACITY> entries{};
        std::array<bool, CAPACITY> valid{};
};

static_assert(FrameScheduler::MAX_LEAD_FRAMES * 2 <= FrameTimestamps::CAPACITY);

/// @param param the `scheduled-output` value; invalid values are reported by the video decoder
inline bool scheduled_output_requested(const char *param) {
        if (param == nullptr) {
                return false;
        }
        char *end = nullptr;
        const long depth = std::strtol(param, &end, 10);
        return end != param && *end == '\0' && depth > 0;
}

#endif // !defined UTILS_FRAME_SCHEDULER_HPP_8C2D4E1F_7A36_4B95_B0E8_3F6A9C1D5E72
