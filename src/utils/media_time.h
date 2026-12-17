/**
 * @file   utils/media_time.h
 * @brief  Capture timestamps carried in the RTP timestamp, and the header extension marking them.
 */

#ifndef UTILS_MEDIA_TIME_H_5B0E3C7A_2F41_4D8B_A6C9_1E7D3F0B9A24
#define UTILS_MEDIA_TIME_H_5B0E3C7A_2F41_4D8B_A6C9_1E7D3F0B9A24

#ifndef __cplusplus
#include <stdbool.h>
#endif
#include <stdint.h>
#include <time.h>

#define MEDIA_TIME_RTP_HZ 90000
#define MEDIA_TIME_EXTN_TYPE 0x5554
#define MEDIA_TIME_EXTN_VERSION 1
/// Extension payload in 32-bit words, as passed to rtp_send_data_hdr()
#define MEDIA_TIME_EXTN_WORDS 1
/// Bytes the extension adds to each packet: its 4-byte header and payload
#define MEDIA_TIME_EXTN_BYTES (4 * (1 + MEDIA_TIME_EXTN_WORDS))

#ifdef __cplusplus
extern "C" {
#endif

/// Neither stepped nor slewed by NTP or htpdate, unlike CLOCK_MONOTONIC (std::chrono::steady_clock)
static inline int64_t media_time_raw_now_ns(void)
{
        struct timespec ts = { 0, 0 };
#ifdef CLOCK_MONOTONIC_RAW
        clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
#else
        clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
        return (int64_t) ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static inline uint32_t media_time_to_rtp90k(int64_t ns)
{
        return (uint32_t) ((uint64_t) ns * 9U / 100000U);
}

/// Signed time from b to a, correct across the 2^32 wrap
static inline int64_t media_time_rtp90k_delta_ns(uint32_t a, uint32_t b)
{
        return (int64_t) (int32_t) (a - b) * 100000 / 9;
}

static inline void media_time_write_marker(unsigned char marker[4 * MEDIA_TIME_EXTN_WORDS])
{
        marker[0] = MEDIA_TIME_EXTN_VERSION;
        marker[1] = marker[2] = marker[3] = 0;
}

/**
 * @param extn  received extension, starting at its 4-byte header (rtp_packet::extn)
 * @param len   extension payload in 32-bit words (rtp_packet::extn_len)
 */
static inline bool media_time_has_marker(const unsigned char *extn, uint16_t type, uint16_t len)
{
        return extn != NULL && type == MEDIA_TIME_EXTN_TYPE && len >= MEDIA_TIME_EXTN_WORDS
                && extn[4] >= MEDIA_TIME_EXTN_VERSION;
}

#ifdef __cplusplus
}
#endif

#endif // !defined UTILS_MEDIA_TIME_H_5B0E3C7A_2F41_4D8B_A6C9_1E7D3F0B9A24
