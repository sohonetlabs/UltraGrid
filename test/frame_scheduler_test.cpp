#include "config.h"
#include "config_unix.h"
#include "config_win32.h"

#include <cppunit/config/SourcePrefix.h>
#include <cstdint>
#include <cstdlib>

#include "frame_scheduler_test.hpp"
#include "utils/frame_scheduler.hpp"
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

int64_t popped(int64_t frame)
{
        return R0 + frame * FT + LATENCY;
}

/// Slot of a frame on the schedule anchored by frame 0 popped at popped(0)
int64_t slot(int64_t frame)
{
        return popped(0) + DEPTH * FT + frame * FT;
}

FrameScheduler::Decision run(FrameScheduler &scheduler, int64_t frame, int64_t now)
{
        return scheduler.schedule(now, stamp(frame), SSRC, FT);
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

        FrameScheduler::Decision first = run(scheduler, 0, popped(0));
        CPPUNIT_ASSERT(first.anchored == FrameScheduler::Anchor::FIRST_FRAME);
        CPPUNIT_ASSERT(first.hand_off);
        CPPUNIT_ASSERT_EQUAL(slot(0), first.due_ns);

        for (int64_t k = 1; k < 100; ++k) {
                FrameScheduler::Decision d = run(scheduler, k, popped(k));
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
                FrameScheduler::Decision d = run(scheduler, k, popped(k));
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
                run(scheduler, k, popped(k));
        }
        for (int64_t k = 300; k < 350; ++k) {
                FrameScheduler::Decision d = run(scheduler, k, popped(k));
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
                run(scheduler, k, popped(k));
        }
        // Frames 20-23 come out of the decoder together, when frame 23 is due to
        const int64_t burst = popped(23);
        CPPUNIT_ASSERT(!run(scheduler, 20, burst).hand_off);
        for (int64_t k = 21; k < 30; ++k) {
                FrameScheduler::Decision d = run(scheduler, k, k <= 23 ? burst : popped(k));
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
                run(scheduler, k, popped(k));
        }
        const int64_t extra = 5 * FT;
        for (int64_t k = 20; k < 20 + DEPTH; ++k) {
                CPPUNIT_ASSERT(!run(scheduler, k, popped(k) + extra).hand_off);
        }
        FrameScheduler::Decision d = run(scheduler, 20 + DEPTH, popped(20 + DEPTH) + extra);
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::LATE_FRAMES);
        CPPUNIT_ASSERT(d.hand_off);
        CPPUNIT_ASSERT_EQUAL(popped(20 + DEPTH) + extra + DEPTH * FT, d.due_ns);

        FrameScheduler::Decision next = run(scheduler, 21 + DEPTH, popped(21 + DEPTH) + extra);
        CPPUNIT_ASSERT(next.hand_off);
        CPPUNIT_ASSERT_EQUAL(d.due_ns + FT, next.due_ns);
}

void
frame_scheduler_test::test_new_ssrc_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, popped(k));
        }
        FrameScheduler::Decision d = scheduler.schedule(popped(10), stamp(10), SSRC + 1, FT);
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::NEW_SSRC);
        CPPUNIT_ASSERT_EQUAL(popped(10) + DEPTH * FT, d.due_ns);
}

void
frame_scheduler_test::test_timestamp_jump_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, popped(k));
        }
        FrameScheduler::Decision d = run(scheduler, 10 + 2500, popped(10));
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::TIMESTAMP_JUMP);
}

void
frame_scheduler_test::test_timestamp_backwards_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, popped(k));
        }
        FrameScheduler::Decision d = run(scheduler, 5, popped(10));
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::TIMESTAMP_JUMP);
}

void
frame_scheduler_test::test_frame_rate_change_reanchors()
{
        FrameScheduler scheduler(DEPTH);
        for (int64_t k = 0; k < 10; ++k) {
                run(scheduler, k, popped(k));
        }
        FrameScheduler::Decision d = scheduler.schedule(popped(10), stamp(10), SSRC, FT / 2);
        CPPUNIT_ASSERT(d.anchored == FrameScheduler::Anchor::FRAME_RATE);
}

void
frame_scheduler_test::test_drift_is_tracked()
{
        const int64_t hour = 3600LL * 25;
        for (int64_t ppm : { -50, 50 }) {
                FrameScheduler scheduler(DEPTH);
                int64_t last_slack = 0;
                for (int64_t k = 0; k < hour; ++k) {
                        int64_t now = R0 + k * FT + k * FT * ppm / 1'000'000 + LATENCY;
                        FrameScheduler::Decision d = run(scheduler, k, now);
                        CPPUNIT_ASSERT(d.hand_off);
                        last_slack = d.due_ns - now;
                }
                FrameScheduler::Stats stats = scheduler.take_stats();
                CPPUNIT_ASSERT_EQUAL(uint64_t{0}, stats.late_drops);
                CPPUNIT_ASSERT_EQUAL(uint64_t{1}, stats.anchors);
                CPPUNIT_ASSERT(std::llabs(last_slack - DEPTH * FT) < 2'000'000);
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

        timestamps.record(5 + 64, 2000, SSRC);
        CPPUNIT_ASSERT(!timestamps.find(5).has_value());
        CPPUNIT_ASSERT_EQUAL(uint32_t{2000}, timestamps.find(5 + 64)->rtp_ts);
}
