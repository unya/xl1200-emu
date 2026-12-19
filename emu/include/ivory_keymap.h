/* SPDX-License-Identifier: MIT */

#ifndef IVORY_KEYMAP_H
#define IVORY_KEYMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Authentic Symbolics 88-key SLB 7-bit key numbers (octal 000..0127). */
typedef enum IvorySlbKey {
    SLB_LOCAL         = 0000,
    SLB_CAPS_LOCK     = 0001,
    SLB_LEFT_HYPER    = 0002,
    SLB_LEFT_META     = 0003,
    SLB_RIGHT_CONTROL = 0004,
    SLB_RIGHT_SUPER   = 0005,
    SLB_SCROLL        = 0006,
    SLB_MODE_LOCK     = 0007,
    SLB_SELECT        = 0010,
    SLB_LEFT_SYMBOL   = 0011,
    SLB_LEFT_SUPER    = 0012,
    SLB_LEFT_CONTROL  = 0013,
    SLB_SPACE         = 0014,
    SLB_RIGHT_META    = 0015,
    SLB_RIGHT_HYPER   = 0016,
    SLB_END           = 0017,
    SLB_Z             = 0020,
    SLB_C             = 0021,
    SLB_B             = 0022,
    SLB_M             = 0023,
    SLB_PERIOD        = 0024,
    SLB_RIGHT_SHIFT   = 0025,
    SLB_REPEAT        = 0026,
    SLB_ABORT         = 0027,
    SLB_LEFT_SHIFT    = 0030,
    SLB_X             = 0031,
    SLB_V             = 0032,
    SLB_N             = 0033,
    SLB_COMMA         = 0034,
    SLB_SLASH         = 0035,
    SLB_RIGHT_SYMBOL  = 0036,
    SLB_HELP          = 0037,
    SLB_RUBOUT        = 0040,
    SLB_S             = 0041,
    SLB_F             = 0042,
    SLB_H             = 0043,
    SLB_K             = 0044,
    SLB_SEMICOLON     = 0045,
    SLB_RETURN        = 0046,
    SLB_COMPLETE      = 0047,
    SLB_NETWORK       = 0050,
    SLB_A             = 0051,
    SLB_D             = 0052,
    SLB_G             = 0053,
    SLB_J             = 0054,
    SLB_L             = 0055,
    SLB_APOSTROPHE    = 0056,
    SLB_LINE          = 0057,
    SLB_FUNCTION      = 0060,
    SLB_W             = 0061,
    SLB_R             = 0062,
    SLB_Y             = 0063,
    SLB_I             = 0064,
    SLB_P             = 0065,
    SLB_RPAREN        = 0066,
    SLB_PAGE          = 0067,
    SLB_TAB           = 0070,
    SLB_Q             = 0071,
    SLB_E             = 0072,
    SLB_T             = 0073,
    SLB_U             = 0074,
    SLB_O             = 0075,
    SLB_LPAREN        = 0076,
    SLB_BACKSPACE     = 0077,
    SLB_COLON         = 0100,
    SLB_2             = 0101,
    SLB_4             = 0102,
    SLB_6             = 0103,
    SLB_8             = 0104,
    SLB_0             = 0105,
    SLB_EQUALS        = 0106,
    SLB_BACKSLASH     = 0107,
    SLB_1             = 0110,
    SLB_3             = 0111,
    SLB_5             = 0112,
    SLB_7             = 0113,
    SLB_9             = 0114,
    SLB_MINUS         = 0115,
    SLB_GRAVE         = 0116,
    SLB_BAR           = 0117,
    SLB_ESCAPE        = 0120,
    SLB_REFRESH       = 0121,
    SLB_SQUARE        = 0122,
    SLB_CIRCLE        = 0123,
    SLB_TRIANGLE      = 0124,
    SLB_CLEAR_INPUT   = 0125,
    SLB_SUSPEND       = 0126,
    SLB_RESUME        = 0127,
    SLB_KEY_COUNT     = 88
} IvorySlbKey;

static inline uint16_t ivory_keymap_slb_down_packet(uint8_t slb_code) {
    return (uint16_t)(0xC000U | ((uint16_t)slb_code & 0x7FU));
}

static inline uint16_t ivory_keymap_slb_up_packet(uint8_t slb_code) {
    return (uint16_t)(0xD000U | ((uint16_t)slb_code & 0x7FU));
}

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

/* Keymap introspection & authentic Symbolics ASCII-to-SLB synthesis */
const char *ivory_keymap_slb_name(uint8_t slb_code);
bool ivory_keymap_find_host_key(IvoryKeymapId profile, uint8_t slb_code,
                                char *out_label, size_t cap);
bool ivory_keymap_ascii_to_slb(char ch, uint8_t *out_slb, bool *out_need_shift);

#endif
