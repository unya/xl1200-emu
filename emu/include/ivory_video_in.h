/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_video_in.h — Host Video Input Streamer (PPM P6, YUV4MPEG2 .y4m,
 *                    SDL3 Camera, and TCP Streaming Y4M)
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
typedef struct FtVideoOut   FtVideoOut;

typedef struct FtCameraInfo {
    uint32_t index;
    char     name[128];
} FtCameraInfo;

/* Parse --framethrower-avp string ("none", "ntsc", "601", "universal", "all",
 * or comma-separated list like "ntsc,601"). Returns true on valid spec. */
bool          ft_parse_avp_mask(const char *spec, uint8_t *out_mask);
const char   *ft_avp_mask_name(uint8_t mask);

/* Enumerate connected SDL3 camera devices without opening hardware.
 * Returns total cameras found (up to max_out entries written to out). */
size_t        ft_video_in_list_cameras(FtCameraInfo *out, size_t max_out);

/* Open a video input source:
 *   - Built-in patterns ("", "bars", "gradient") -> returns NULL with empty err_buf
 *   - "camera" or "camera:<index>"               -> live SDL3 camera capture
 *   - "tcp-listen:<[addr:]port>"                 -> live TCP YUV4MPEG2 stream server
 *   - "<file.ppm>" or "<file.y4m>"               -> PPM P6 or Y4M (4:2:0/4:2:2/4:4:4)
 * Returns NULL on error with a human-readable message in err_buf. */
FtVideoInput *ft_video_in_open(const char *path, char *err_buf, size_t err_cap);
void          ft_video_in_close(FtVideoInput *vin);

/* For tcp-listen sources, return the actual bound TCP port (supports ephemeral port 0).
 * Returns 0 for non-TCP sources or NULL. */
uint16_t      ft_video_in_bound_port(const FtVideoInput *vin);

/* Advance playback / poll live capture (non-blocking; loops at EOF for .y4m).
 * Returns true if a new frame is ready to push via vme_framethrower_set_video_frame(). */
bool          ft_video_in_poll(FtVideoInput *vin, uint64_t elapsed_us,
                               const uint32_t **out_rgba,
                               uint32_t *out_w, uint32_t *out_h,
                               uint32_t *out_seq);

/* Open a FrameThrower DVC video-out sink (YUV4MPEG2 4:2:2 C422):
 *   - "tcp-connect:<[addr:]port>" -> live TCP Y4M stream (e.g. to ffmpeg or peer XL1200)
 *   - "<file.y4m>"                -> YUV4MPEG2 C422 file recording */
FtVideoOut   *ft_video_out_open(const char *spec, uint32_t fps,
                                char *err_buf, size_t err_cap);
bool          ft_video_out_write_frame(FtVideoOut *vout, const uint32_t *rgba,
                                       uint32_t width, uint32_t height);
void          ft_video_out_close(FtVideoOut *vout);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_VIDEO_IN_H */
