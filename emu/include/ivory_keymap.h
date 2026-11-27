/* SPDX-License-Identifier: MIT */

#ifndef IVORY_KEYMAP_H
#define IVORY_KEYMAP_H

#include <stdbool.h>
#include <stdint.h>

typedef enum IvoryKeymapId {
    IVORY_KEYMAP_XL1200 = 0,      /* cli: "xl1200",      badge: "XL" */
    IVORY_KEYMAP_NXP_DEFAULT = 1, /* cli: "nxp-default", badge: "NXP" */
    IVORY_KEYMAP_NCD_N101 = 2,    /* cli: "ncd-n101",    badge: "NCD" */
    IVORY_KEYMAP_NDS = 3,         /* cli: "nds",         badge: "NDS" */
    IVORY_KEYMAP_SUN_TYPE4 = 4,   /* cli: "sun-type-4",  badge: "SUN4" */
    IVORY_KEYMAP_SGI_IRIS = 5,    /* cli: "sgi-iris",    badge: "SGI" */
    IVORY_KEYMAP_PC_101 = 6,      /* cli: "pc-101",      badge: "PC" */
    IVORY_KEYMAP_MAC_EXT = 7,     /* cli: "mac-ext",     badge: "MAC" */
    IVORY_KEYMAP_NXP_ASCII = 8,   /* cli: "nxp-ascii",   badge: "ASC" */
    IVORY_KEYMAP_COUNT = 9
} IvoryKeymapId;

typedef struct IvoryKeymapInfo {
    IvoryKeymapId id;
    const char   *cli_name;
    const char   *badge_tag;
    const char   *display_name;
    const char   *source_ref;
} IvoryKeymapInfo;

typedef void (*IvoryKeymapEmitFn)(void *ctx, uint16_t slb_packet);

typedef struct IvoryKeymapState {
    IvoryKeymapId profile;
    int8_t        pressed_slb[512]; /* SLB 0..0127 active for scancode, or -1 */
    bool          shift_l_down;
    bool          shift_r_down;
    bool          ctrl_l_down;
    bool          ctrl_r_down;
    bool          shift_suppressed;
    bool          ascii_prefix_armed;
    uint8_t       ascii_oneshot_mods; /* 0x01=Shift, 0x02=Ctrl, 0x04=Meta, 0x08=Super, 0x10=Hyper, 0x20=Symbol */
} IvoryKeymapState;

const IvoryKeymapInfo *ivory_keymap_info(IvoryKeymapId id);
bool ivory_keymap_parse_name(const char *name, IvoryKeymapId *out_id);
void ivory_keymap_init(IvoryKeymapState *km, IvoryKeymapId profile);
void ivory_keymap_set_profile(IvoryKeymapState *km, IvoryKeymapId profile,
                              IvoryKeymapEmitFn emit, void *ctx);
void ivory_keymap_release_all(IvoryKeymapState *km, IvoryKeymapEmitFn emit, void *ctx);
void ivory_keymap_handle_key(IvoryKeymapState *km, uint32_t sdl_scancode,
                             bool is_down, bool is_repeat,
                             IvoryKeymapEmitFn emit, void *ctx);
int  ivory_keymap_scancode_to_slb(IvoryKeymapId profile, uint32_t sdl_scancode, bool shifted);

#endif
