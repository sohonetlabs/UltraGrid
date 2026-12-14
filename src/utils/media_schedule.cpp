/**
 * @file   utils/media_schedule.cpp
 */

#include "utils/media_schedule.h"

#include <cstdlib>
#include <mutex>

#include "utils/media_time.h"

namespace {

/// DeckLink audio buffer depth held by its drift fixer (TARGET_BUFFER_DEFAULT samples at 48 kHz)
constexpr int64_t AUDIO_DEVICE_BUFFER_NS = 2700LL * 1'000'000'000 / 48000;
/// Low-latency DeckLink output shows a handed-off frame at its next frame boundary
constexpr int64_t VIDEO_DEVICE_FRAMES = 1;
/// Video stopped publishing: the stream ended or fell back to just-in-time
constexpr int64_t STALE_NS = 1'000'000'000LL;
/// Further from now than any buffer depth, so the audio is from another stream
constexpr int64_t IMPLAUSIBLE_NS = 5'000'000'000LL;

std::mutex lock;
bool valid = false;
uint32_t ts_ref = 0;
int64_t due_ref = 0;
int64_t frame_time = 0;
int64_t published_at = 0;

} // namespace

void media_schedule_publish(uint32_t ts, int64_t due_ns, int64_t frame_time_ns)
{
        std::lock_guard<std::mutex> lk(lock);
        valid = true;
        ts_ref = ts;
        due_ref = due_ns;
        frame_time = frame_time_ns;
        published_at = media_time_raw_now_ns();
}

void media_schedule_clear(void)
{
        std::lock_guard<std::mutex> lk(lock);
        valid = false;
}

bool media_schedule_audio_due(uint32_t rtp_ts, int64_t now_ns, int64_t *due_ns)
{
        std::lock_guard<std::mutex> lk(lock);
        if (!valid || now_ns - published_at > STALE_NS) {
                return false;
        }
        int64_t audio_lead = AUDIO_DEVICE_BUFFER_NS - VIDEO_DEVICE_FRAMES * frame_time;
        int64_t due = due_ref + media_time_rtp90k_delta_ns(rtp_ts, ts_ref) - audio_lead;
        if (std::llabs(due - now_ns) > IMPLAUSIBLE_NS) {
                return false;
        }
        *due_ns = due;
        return true;
}
