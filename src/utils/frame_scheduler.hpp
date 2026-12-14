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
 * fixed time after capture. Times are in ns. Not thread-safe; owned by the display thread.
 */
class FrameScheduler {
public:
        enum class Anchor { NONE, FIRST_FRAME, NEW_SSRC, FRAME_RATE, TIMESTAMP_JUMP, LATE_FRAMES };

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
                int64_t min_slack_ns = std::numeric_limits<int64_t>::max();
                int64_t max_slack_ns = std::numeric_limits<int64_t>::min();
                int64_t slack_sum_ns = 0;
                uint64_t slack_samples = 0;
                int64_t drift_ns = 0; ///< total nudge applied, positive delays the schedule
        };

        static constexpr int64_t DRIFT_WINDOW_NS = 10'000'000'000LL;
        static constexpr int64_t MAX_DRIFT_PPM = 100;
        static constexpr int64_t TIMESTAMP_JUMP_NS = 1'000'000'000LL;

        explicit FrameScheduler(int depth_frames) : depth(depth_frames) {}

        Decision schedule(int64_t now_ns, uint32_t rtp_ts, uint32_t ssrc, int64_t frame_time_ns)
        {
                Anchor reason = anchor_reason(now_ns, rtp_ts, ssrc, frame_time_ns);
                if (reason != Anchor::NONE) {
                        return anchor(now_ns, rtp_ts, ssrc, frame_time_ns, reason);
                }

                int64_t stamp_gap = media_time_rtp90k_delta_ns(rtp_ts, last_ts);
                int64_t skipped = (stamp_gap + frame_time / 2) / frame_time - 1;
                if (skipped > 0) {
                        stats.missing += skipped;
                }
                last_ts = rtp_ts;
                last_now = now_ns;

                int64_t due = due_ref + media_time_rtp90k_delta_ns(rtp_ts, ts_ref);
                int64_t slack = due - now_ns;
                record_slack(now_ns, slack);
                due += drift_step();
                ts_ref = rtp_ts;
                due_ref = due;

                if (slack < -frame_time / 2) {
                        if (++consecutive_late > depth) {
                                return anchor(now_ns, rtp_ts, ssrc, frame_time_ns, Anchor::LATE_FRAMES);
                        }
                        stats.late_drops += 1;
                        return { false, now_ns, Anchor::NONE };
                }
                consecutive_late = 0;
                stats.frames += 1;
                return { true, std::max(due, now_ns), Anchor::NONE };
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
        Anchor anchor_reason(int64_t now_ns, uint32_t rtp_ts, uint32_t ssrc, int64_t frame_time_ns) const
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
                if (stamp_gap <= 0 || std::llabs(stamp_gap - (now_ns - last_now)) > TIMESTAMP_JUMP_NS) {
                        return Anchor::TIMESTAMP_JUMP;
                }
                return Anchor::NONE;
        }

        Decision anchor(int64_t now_ns, uint32_t rtp_ts, uint32_t ssrc, int64_t frame_time_ns, Anchor reason)
        {
                anchored = true;
                frame_time = frame_time_ns;
                last_ssrc = ssrc;
                last_ts = ts_ref = rtp_ts;
                last_now = now_ns;
                due_ref = now_ns + depth * frame_time;
                consecutive_late = 0;
                window_start = now_ns;
                window_min = std::numeric_limits<int64_t>::max();
                target_slack.reset();
                correction = 0;
                stats.anchors += 1;
                stats.frames += 1;
                record_slack(now_ns, due_ref - now_ns);
                return { true, due_ref, reason };
        }

        void record_slack(int64_t now_ns, int64_t slack)
        {
                stats.min_slack_ns = std::min(stats.min_slack_ns, slack);
                stats.max_slack_ns = std::max(stats.max_slack_ns, slack);
                stats.slack_sum_ns += slack;
                stats.slack_samples += 1;
                window_min = std::min(window_min, slack);
                if (now_ns - window_start < DRIFT_WINDOW_NS) {
                        return;
                }
                // The first window's minimum is the target: it is where the path settled after anchoring
                if (!target_slack) {
                        target_slack = window_min;
                } else {
                        correction = *target_slack - window_min;
                }
                window_start = now_ns;
                window_min = std::numeric_limits<int64_t>::max();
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
        int64_t last_now = 0;
        uint32_t ts_ref = 0;
        int64_t due_ref = 0;
        int consecutive_late = 0;
        int64_t window_start = 0;
        int64_t window_min = std::numeric_limits<int64_t>::max();
        std::optional<int64_t> target_slack;
        int64_t correction = 0;
        Stats stats;
};

/**
 * Sender timestamps of frames in the async decoder, by the receiver's frame sequence number.
 * Written by the decompress thread, read by the display thread.
 */
class FrameTimestamps {
public:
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
        /// Well above the decoded queue (8) plus frames in flight in the codec
        static constexpr size_t CAPACITY = 64;
        mutable std::mutex lock;
        std::array<Entry, CAPACITY> entries{};
        std::array<bool, CAPACITY> valid{};
};

#endif // !defined UTILS_FRAME_SCHEDULER_HPP_8C2D4E1F_7A36_4B95_B0E8_3F6A9C1D5E72
