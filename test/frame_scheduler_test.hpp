#ifndef FRAME_SCHEDULER_TEST_HPP_4A7E2D9C_0B31_4F6E_8C5A_9D1B3E7F2A60
#define FRAME_SCHEDULER_TEST_HPP_4A7E2D9C_0B31_4F6E_8C5A_9D1B3E7F2A60

#include <cppunit/extensions/HelperMacros.h>

class frame_scheduler_test : public CPPUNIT_NS::TestFixture
{
  CPPUNIT_TEST_SUITE( frame_scheduler_test );
  CPPUNIT_TEST( test_rtp90k_round_trip );
  CPPUNIT_TEST( test_rtp90k_delta_across_wrap );
  CPPUNIT_TEST( test_marker );
  CPPUNIT_TEST( test_steady_stream );
  CPPUNIT_TEST( test_lost_frame_keeps_slots );
  CPPUNIT_TEST( test_input_loss_resumes_without_anchor );
  CPPUNIT_TEST( test_burst_after_stall );
  CPPUNIT_TEST( test_consistently_late_reanchors );
  CPPUNIT_TEST( test_new_ssrc_reanchors );
  CPPUNIT_TEST( test_timestamp_jump_reanchors );
  CPPUNIT_TEST( test_timestamp_backwards_reanchors );
  CPPUNIT_TEST( test_frame_rate_change_reanchors );
  CPPUNIT_TEST( test_drift_is_tracked );
  CPPUNIT_TEST( test_decode_backlog_steps_earlier );
  CPPUNIT_TEST( test_lead_is_capped );
  CPPUNIT_TEST( test_small_latency_change_slews );
  CPPUNIT_TEST( test_decode_jitter_does_not_step );
  CPPUNIT_TEST( test_stall_does_not_step );
  CPPUNIT_TEST( test_latency_swing_settles );
  CPPUNIT_TEST( test_pbuf_skips_audio_behind_step );
  CPPUNIT_TEST( test_frame_timestamps_lookup );
  CPPUNIT_TEST_SUITE_END();

public:
  void setUp();
  void tearDown();

  void test_rtp90k_round_trip();
  void test_rtp90k_delta_across_wrap();
  void test_marker();
  void test_steady_stream();
  void test_lost_frame_keeps_slots();
  void test_input_loss_resumes_without_anchor();
  void test_burst_after_stall();
  void test_consistently_late_reanchors();
  void test_new_ssrc_reanchors();
  void test_timestamp_jump_reanchors();
  void test_timestamp_backwards_reanchors();
  void test_frame_rate_change_reanchors();
  void test_drift_is_tracked();
  void test_decode_backlog_steps_earlier();
  void test_lead_is_capped();
  void test_small_latency_change_slews();
  void test_decode_jitter_does_not_step();
  void test_stall_does_not_step();
  void test_latency_swing_settles();
  void test_pbuf_skips_audio_behind_step();
  void test_frame_timestamps_lookup();
};

#endif // !defined FRAME_SCHEDULER_TEST_HPP_4A7E2D9C_0B31_4F6E_8C5A_9D1B3E7F2A60
