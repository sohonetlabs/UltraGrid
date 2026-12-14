/**
 * @file   utils/media_schedule.h
 * @brief  The video display schedule, shared so received audio plays in step with it.
 */

#ifndef UTILS_MEDIA_SCHEDULE_H_3E9A1C5B_6D27_4F80_9B4E_2C8D7A0F1B36
#define UTILS_MEDIA_SCHEDULE_H_3E9A1C5B_6D27_4F80_9B4E_2C8D7A0F1B36

#ifndef __cplusplus
#include <stdbool.h>
#endif
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// @param due_ref_ns  receiver raw clock (media_time_raw_now_ns()) when the frame stamped ts_ref is handed off
void media_schedule_publish(uint32_t ts_ref, int64_t due_ref_ns, int64_t frame_time_ns);
void media_schedule_clear(void);

/**
 * When audio stamped rtp_ts should be written to the display so it is heard with the video of the same capture time.
 * @retval false video is not being scheduled, so audio keeps its own timing
 */
bool media_schedule_audio_due(uint32_t rtp_ts, int64_t now_ns, int64_t *due_ns);

#ifdef __cplusplus
}
#endif

#endif // !defined UTILS_MEDIA_SCHEDULE_H_3E9A1C5B_6D27_4F80_9B4E_2C8D7A0F1B36
