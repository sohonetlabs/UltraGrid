#ifdef HAVE_CONFIG_H
#include "config.h"
#include "config_unix.h"
#include "config_win32.h"
#endif

#ifdef HAVE_CPPUNIT

#include <cppunit/config/SourcePrefix.h>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "frame_scheduler_test.hpp"
#include "rtp/pbuf.h"
#include "tv.h"
#include "utils/frame_scheduler.hpp"
#include "utils/media_schedule.h"
#include "utils/media_time.h"

CPPUNIT_TEST_SUITE_REGISTRATION( frame_scheduler_test );

namespace {

constexpr int DEPTH = 2;
constexpr int64_t FT = 40'000'000; ///< 25p, exactly 3600 ticks at 90 kHz
constexpr int64_t R0 = 1'000'000'000'000LL;
constexpr int64_t LATENCY = 5'000'000;
constexpr uint32_t SSRC = 0x1234;

uint32_t stamp(int64_t frame)
{
        return media_time_to_rtp90k(frame * FT);
}

int64_t decoded(int64_t frame)
{
        return R0 + frame * FT + LATENCY;
}

/// Slot of a frame on the schedule anchored by frame 0 decoded at decoded(0)
int64_t slot(int64_t frame)
{
        return decoded(0) + DEPTH * FT + frame * FT;
}

/// Frame `frame`, finished decoding at `ready` and collected at `now`
FrameScheduler::Decision run(FrameScheduler &scheduler, int64_t frame, int64_t now, int64_t ready)
{
        return scheduler.schedule(now, ready, stamp(frame), SSRC, FT);
}

/// Frame `frame`, collected as soon as it is decoded at `now`
FrameScheduler::Decision run(FrameScheduler &scheduler, int64_t frame, int64_t now)
{
        return run(scheduler, frame, now, now);
}

/// A one-packet audio frame carrying the capture-time marker; pbuf takes ownership
rtp_packet *marked_audio_packet(uint32_t ts, uint16_t seq)
{
        auto *pkt = static_cast<rtp_packet *>(calloc(1, sizeof(rtp_packet) + MEDIA_TIME_EXTN_BYTES));
        pkt->extn = reinterpret_cast<unsigned char *>(pkt + 1);
        media_time_write_marker(pkt->extn + 4);
        pkt->extn_type = MEDIA_TIME_EXTN_TYPE;
        pkt->extn_len = MEDIA_TIME_EXTN_WORDS;
        pkt->ts = ts;
        pkt->seq = seq;
        pkt->m = 1;
        return pkt;
}

int record_decoded_ts(struct coded_data *cdata, void *decoded, struct pbuf_stats *)
{
        static_cast<std::vector<uint32_t> *>(decoded)->push_back(cdata->data->ts);
        return 1;
}

} // namespace

void
frame_scheduler_test::setUp()
{
}

void
frame_scheduler_test::tearDown()
{
}

void
frame_scheduler_test::test_rtp90k_round_trip()
{
        CPPUNIT_ASSERT_EQUAL(uint32_t{90000}, media_time_to_rtp90k(1'000'000'000));
        CPPUNIT_ASSERT_EQUAL(int64_t{1'000'000'000}, media_time_rtp90k_delta_ns(90000, 0));
        CPPUNIT_ASSERT_EQUAL(int64_t{-40'000'000}, media_time_rtp90k_delta_ns(0, 3600));
}

void
frame_scheduler_test::test_rtp90k_delta_across_wrap()
{
        CPPUNIT_ASSERT_EQUAL(int64_t{(100 + 256) * 100000LL / 9},
                        media_time_rtp90k_delta_ns(100, 0xFFFFFF00U));
        CPPUNIT_ASSERT_EQUAL(int64_t{-(100 + 256) * 100000LL / 9},
                        media_time_rtp90k_delta_ns(0xFFFFFF00U, 100));
}

void
frame_scheduler_test::test_marker()
{
        unsigned char received[4 + 4 * MEDIA_TIME_EXTN_WORDS] = {};
        media_time_write_marker(received + 4);

        CPPUNIT_ASSERT(media_time_has_marker(received, MEDIA_TIME_EXTN_TYPE, MEDIA_TIME_EXTN_WORDS));
        CPPUNIT_ASSERT(!media_time_has_marker(received, 0xBEDE, MEDIA_TIME_EXTN_WORDS));
        CPPUNIT_ASSERT(!media_time_has_marker(received, MEDIA_TIME_EXTN_TYPE, 0));
        CPPUNIT_ASSERT(!media_time_has_marker(nullptr, MEDIA_TIME_EXTN_TYPE, MEDIA_TIME_EXTN_WORDS));
        received[4] = 0;
        CPPUNIT_ASSERT(!media_time_has_marker(received, MEDIA_TIME_EXTN_TYPE, MEDIA_TIME_EXTN_WORDS));
}

void
frame_scheduler_test::test_steady_stream()
{
        FrameScheduler scheduler(DEPTH);

        FrameScheduler::Decision first = run(scheduler, 0, decoded(0));
        CPPUNIT_ASSERT(first.anchored == FrameScheduler::Anchor::FIRST_FRAME);
        CPPUNIT_ASSERT(first.hand_off);
        CPPUNIT_ASSERT_EQUAL(slot(0), first.due_ns);

        for (int64_t k = 1; k < 100; ++k) {
                FrameScheduler::Decision d = run(scheduler, k, decoded(k));
                CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::NONE);
                CPPUNIT_ASSERT(d.hand_off);
                CPPUNIT_ASSERT_EQUAL(slot(k), d.due_ns);
        }

        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{100}, stats.frames);
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.missing);
        CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.anchors);
}

void
frame_scheduler_test::test_lost_frame_keeps_slots()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 20; ++k) {
                if (k == 10) {
                        continue;
                }
                FrameScheduler::Decision d = run(scheduler, k, decoded(k));
                CPPUNIT_ASSERT(d.hand_off);
                CPPUNIT_ASSERT_EQUAL(slot(k), d.due_ns);
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.missing);
        CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.anchors);
}

void
frame_scheduler_test::test_input_loss_resumes_without_anchor()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 50; ++k) {
                run(scheduler, k, decoded(k));
        }
        for (int64_t k = 300; k < 350; ++k) {
                FrameScheduler::Decision d = run(scheduler, k, decoded(k));
                CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::NONE);
                CPPUNIT_ASSERT(d.hand_off);
                CPPUNIT_ASSERT_EQUAL(slot(k), d.due_ns);
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{250}, stats.missing);
        CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.anchors);
}

void
frame_scheduler_test::test_burst_after_stall()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 20; ++k) {
                run(scheduler, k, decoded(k));
        }
        // The display thread stalls and collects frames 20-23 together, when frame 23 is decoded
        const int64_t burst = decoded(23);
        CPPUNIT_ASSERT(!run(scheduler, 20, burst, decoded(20)).hand_off);
        for (int64_t k = 21; k < 30; ++k) {
                FrameScheduler::Decision d = run(scheduler, k, k <= 23 ? burst : decoded(k), decoded(k));
                CPPUNIT_ASSERT(d.hand_off);
                CPPUNIT_ASSERT_EQUAL(slot(k), d.due_ns);
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.late_drops);
        CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.anchors);
}

void
frame_scheduler_test::test_consistently_late_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 20; ++k) {
                run(scheduler, k, decoded(k));
        }
        const int64_t extra = 5 * FT;
        for (int64_t k = 20; k < 20 + DEPTH; ++k) {
                CPPUNIT_ASSERT(!run(scheduler, k, decoded(k) + extra).hand_off);
        }
        FrameScheduler::Decision d = run(scheduler, 20 + DEPTH, decoded(20 + DEPTH) + extra);
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::LATE_FRAMES);
        CPPUNIT_ASSERT(d.hand_off);
        CPPUNIT_ASSERT_EQUAL(decoded(20 + DEPTH) + extra + DEPTH * FT, d.due_ns);

        FrameScheduler::Decision next = run(scheduler, 21 + DEPTH, decoded(21 + DEPTH) + extra);
        CPPUNIT_ASSERT(next.hand_off);
        CPPUNIT_ASSERT_EQUAL(d.due_ns + FT, next.due_ns);
}

void
frame_scheduler_test::test_new_ssrc_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, decoded(k));
        }
        FrameScheduler::Decision d = scheduler.schedule(decoded(10), decoded(10), stamp(10), SSRC + 1, FT);
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::NEW_SSRC);
        CPPUNIT_ASSERT_EQUAL(decoded(10) + DEPTH * FT, d.due_ns);
}

void
frame_scheduler_test::test_timestamp_jump_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, decoded(k));
        }
        FrameScheduler::Decision d = run(scheduler, 10 + 2500, decoded(10));
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::TIMESTAMP_JUMP);
}

void
frame_scheduler_test::test_timestamp_backwards_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, decoded(k));
        }
        FrameScheduler::Decision d = run(scheduler, 5, decoded(10));
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::TIMESTAMP_JUMP);
}

void
frame_scheduler_test::test_frame_rate_change_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, decoded(k));
        }
        FrameScheduler::Decision d = scheduler.schedule(decoded(10), decoded(10), stamp(10), SSRC, FT / 2);
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::FRAME_RATE);
}

void
frame_scheduler_test::test_drift_is_tracked()
{
        const int64_t hour = 3600LL * 25;
        const int64_t ppm_max = 50;
        for (int64_t ppm : { -ppm_max, ppm_max }) {
                FrameScheduler scheduler(DEPTH);
                int64_t last_lead = 0;
                for (int64_t k = 0; k < hour; ++k) {
                        int64_t now = R0 + k * FT + k * FT * ppm / 1'000'000 + LATENCY;
                        FrameScheduler::Decision d = run(scheduler, k, now);
                        CPPUNIT_ASSERT(d.hand_off);
                        last_lead = d.due_ns - now;
                }
                FrameScheduler::Stats stats = scheduler.take_stats();
                CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
                CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.anchors);
                // A window's worth of drift builds up before it is measured and slewed off
                CPPUNIT_ASSERT(std::llabs(last_lead - DEPTH * FT) < 2 * FrameScheduler::LEAD_WINDOW_NS * ppm_max / 1'000'000);
        }
}

void
frame_scheduler_test::test_decode_backlog_steps_earlier()
{
        // The first frame is decoded after the decoder's warm-up; the frames queued behind it then
        // come out of the in-order decoder one decode time apart
        const int64_t warm_up = 400'000'000;
        const int64_t decode_time = 10'000'000;
        FrameScheduler scheduler(DEPTH);
        int64_t ready = decoded(0) + warm_up;
        int64_t handed_off = run(scheduler, 0, ready).due_ns;
        CPPUNIT_ASSERT_EQUAL(slot(0) + warm_up, handed_off);

        int64_t stepped_at = -1;
        for (int64_t k = 1; k < 4 * FrameScheduler::SETTLE_WINDOW_NS / FT; ++k) {
                ready = std::max(decoded(k), ready + decode_time);
                // The display thread collects the next frame once it has handed off the previous one
                FrameScheduler::Decision d = run(scheduler, k, std::max(ready, handed_off), ready);
                if (d.anchored == FrameScheduler::Anchor::DECODE_BACKLOG) {
                        CPPUNIT_ASSERT_EQUAL(int64_t{-1}, stepped_at);
                        stepped_at = k;
                }
                if (d.hand_off) {
                        handed_off = d.due_ns;
                        if (stepped_at != -1) {
                                CPPUNIT_ASSERT_EQUAL(slot(k), d.due_ns);
                        }
                }
        }
        CPPUNIT_ASSERT(stepped_at > 0);
        CPPUNIT_ASSERT(decoded(stepped_at) - (decoded(0) + warm_up) <
                       FrameScheduler::SETTLE_DELAY_NS + FrameScheduler::SETTLE_WINDOW_NS + FT);

        // The frames queued behind the warm-up are skipped once, without re-anchoring
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{2}, stats.anchors);
        CPPUNIT_ASSERT(stats.late_drops <= static_cast<uint64_t>(warm_up / FT + 1));
}

void
frame_scheduler_test::test_lead_is_capped()
{
        // An encoder that slows by 1.5 s over 2 s, then recovers as fast, leaving more lead than the queue holds
        const int64_t ramp = 50;
        const int64_t peak = 1'500'000'000;
        auto extra = [&](int64_t k) {
                if (k < 100 || k >= 100 + 2 * ramp) {
                        return int64_t{0};
                }
                int64_t phase = k - 100;
                return peak * (phase < ramp ? phase : 2 * ramp - phase) / ramp;
        };
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 100 + 2 * ramp; ++k) {
                run(scheduler, k, decoded(k) + extra(k));
        }
        scheduler.take_stats();

        for (int64_t k = 100 + 2 * ramp; k < 1000; ++k) {
                FrameScheduler::Decision d = run(scheduler, k, decoded(k));
                CPPUNIT_ASSERT(d.hand_off);
                CPPUNIT_ASSERT(d.due_ns - decoded(k) <= FrameScheduler::max_lead_ns(FT));
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
        CPPUNIT_ASSERT(stats.lead_limited > 0);
}

void
frame_scheduler_test::test_small_latency_change_slews()
{
        const int64_t extra = 30'000'000;
        FrameScheduler scheduler(DEPTH);
        int64_t last_lead = 0;
        for (int64_t k = 0; k < 20000; ++k) {
                int64_t ready = decoded(k) + (k >= 10 ? extra : 0);
                FrameScheduler::Decision d = run(scheduler, k, ready);
                CPPUNIT_ASSERT(d.hand_off);
                CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::NONE || k == 0);
                last_lead = d.due_ns - ready;
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
        CPPUNIT_ASSERT(std::llabs(last_lead - DEPTH * FT) < 1'000'000);
}

void
frame_scheduler_test::test_decode_jitter_does_not_step()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 3000; ++k) {
                int64_t ready = decoded(k) + (k % 37 == 0 ? 30'000'000 : 0) + (k == 500 ? 80'000'000 : 0);
                CPPUNIT_ASSERT(run(scheduler, k, ready).hand_off);
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
        CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.anchors);
}

void
frame_scheduler_test::test_stall_does_not_step()
{
        // A sender encoder stall delays a run of frames by more than a frame, but not past their lead
        const int64_t stall = 60'000'000;
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 500; ++k) {
                int64_t ready = decoded(k) + (k >= 100 && k < 112 ? stall : 0);
                FrameScheduler::Decision d = run(scheduler, k, ready);
                CPPUNIT_ASSERT(d.hand_off);
                CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::NONE || k == 0);
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
}

void
frame_scheduler_test::test_latency_swing_settles()
{
        // A sender encoder that falls behind on heavy content: 400 ms more latency over 4 s, recovered over 16 s
        const int64_t cycle = 500;
        const int64_t rise = 100;
        const int64_t swing = 400'000'000;
        auto extra = [&](int64_t k) {
                int64_t phase = k % cycle;
                return phase < rise ? swing * phase / rise : swing * (cycle - phase) / (cycle - rise);
        };
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < cycle; ++k) {
                run(scheduler, k, decoded(k) + extra(k));
        }
        scheduler.take_stats();

        for (int64_t k = cycle; k < 20 * cycle; ++k) {
                CPPUNIT_ASSERT(run(scheduler, k, decoded(k) + extra(k)).hand_off);
        }
        FrameScheduler::Stats stats = scheduler.take_stats();
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
        CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.anchors);
        CPPUNIT_ASSERT(stats.min_lead_ns > 0);
}

void
frame_scheduler_test::test_pbuf_skips_audio_behind_step()
{
        const int64_t ms = 1'000'000;
        const uint32_t newer = media_time_to_rtp90k(FT);
        // Polled between the two deadlines, then late enough that both have passed in one poll
        for (const std::vector<int64_t> &polls_ms : { std::vector<int64_t>{ 300, 1000 }, std::vector<int64_t>{ 1000 } }) {
                const int64_t now = media_time_raw_now_ns();
                struct pbuf *buf = pbuf_init(nullptr);
                media_schedule_publish(0, now + 600 * ms, FT);
                pbuf_insert(buf, marked_audio_packet(0, 1));
                // The video schedule re-anchors 400 ms earlier, so newer audio is due before the queued audio
                media_schedule_publish(0, now + 200 * ms, FT);
                pbuf_insert(buf, marked_audio_packet(newer, 2));

                std::vector<uint32_t> decoded;
                const time_ns_t start = get_time_in_ns();
                for (int64_t poll : polls_ms) {
                        while (pbuf_decode(buf, start + poll * ms, record_decoded_ts, &decoded)) {
                        }
                }
                pbuf_destroy(buf);
                media_schedule_clear();

                CPPUNIT_ASSERT(decoded == std::vector<uint32_t>({ newer }));
        }
}

void
frame_scheduler_test::test_frame_timestamps_lookup()
{
        FrameTimestamps timestamps;
        timestamps.record(5, 1000, SSRC);

        auto found = timestamps.find(5);
        CPPUNIT_ASSERT(found.has_value());
        CPPUNIT_ASSERT_EQUAL(uint32_t{1000}, found->rtp_ts);
        CPPUNIT_ASSERT_EQUAL(SSRC, found->ssrc);
        CPPUNIT_ASSERT(!timestamps.find(6).has_value());

        timestamps.record(5 + FrameTimestamps::CAPACITY, 2000, SSRC);
        CPPUNIT_ASSERT(!timestamps.find(5).has_value());
        CPPUNIT_ASSERT_EQUAL(uint32_t{2000}, timestamps.find(5 + FrameTimestamps::CAPACITY)->rtp_ts);
}

#endif // defined HAVE_CPPUNIT
