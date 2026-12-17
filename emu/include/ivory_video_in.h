/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_video_in.h — Host Video Input Streamer (PPM P6 & YUV4MPEG2 .y4m)
 *                    for Symbolics FrameThrower AVP DVC Framegrabbing
 */

#ifndef IVORY_VIDEO_IN_H
#define IVORY_VIDEO_IN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FtVideoInput FtVideoInput;

/* Parse --framethrower-avp string ("none", "ntsc", "601", "universal", "all",
 * or comma-separated list like "ntsc,601"). Returns true on valid spec. */
bool          ft_parse_avp_mask(const char *spec, uint8_t *out_mask);
const char   *ft_avp_mask_name(uint8_t mask);

/* Open a .ppm (P6) or .y4m (YUV4MPEG2 4:2:0 / 4:4:4) video input file.
 * Returns NULL for built-in patterns ("", "bars", "gradient") or on error. */
FtVideoInput *ft_video_in_open(const char *path, char *err_buf, size_t err_cap);
void          ft_video_in_close(FtVideoInput *vin);

/* Advance streaming playback by elapsed_us (loops at EOF for .y4m).
 * Returns true if a new frame is ready to push via vme_framethrower_set_video_frame(). */
bool          ft_video_in_poll(FtVideoInput *vin, uint64_t elapsed_us,
                               const uint32_t **out_rgba,
                               uint32_t *out_w, uint32_t *out_h,
                               uint32_t *out_seq);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_VIDEO_IN_H */
