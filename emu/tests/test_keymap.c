/*
 * SPDX-License-Identifier: MIT
 *
 * test_keymap.c — Standalone unit tests for Ivory multi-profile keymap engine.
 */

#include "ivory_keymap.h"

#include <SDL3/SDL_scancode.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct PacketLog {
    uint16_t pkts[128];
    size_t   count;
} PacketLog;

static void record_pkt(void *ctx, uint16_t pkt) {
    PacketLog *log = (PacketLog *)ctx;
    assert(log->count < 128U);
    log->pkts[log->count++] = pkt;
}

static uint16_t down_pkt(int slb) {
    return (uint16_t)(0xC000U | ((uint16_t)slb & 0x7FU));
}

static uint16_t up_pkt(int slb) {
    return (uint16_t)(0xD000U | ((uint16_t)slb & 0x7FU));
}

static void test_metadata_and_parse(void) {
    assert(ivory_keymap_info((IvoryKeymapId)-1) == NULL);
    assert(ivory_keymap_info(IVORY_KEYMAP_COUNT) == NULL);

    for (int i = 0; i < IVORY_KEYMAP_COUNT; ++i) {
        const IvoryKeymapInfo *info = ivory_keymap_info((IvoryKeymapId)i);
        assert(info != NULL);
        assert((int)info->id == i);
        assert(info->cli_name != NULL && info->badge_tag != NULL);
        assert(info->display_name != NULL && info->source_ref != NULL);

        IvoryKeymapId parsed = IVORY_KEYMAP_COUNT;
        assert(ivory_keymap_parse_name(info->cli_name, &parsed));
        assert(parsed == info->id);
        assert(ivory_keymap_parse_name(info->badge_tag, &parsed));
        assert(parsed == info->id);
    }

    IvoryKeymapId id = IVORY_KEYMAP_COUNT;
    assert(ivory_keymap_parse_name("DEFAULT", &id) && id == IVORY_KEYMAP_XL1200);
    assert(ivory_keymap_parse_name("NxP", &id) && id == IVORY_KEYMAP_NXP_DEFAULT);
    assert(ivory_keymap_parse_name("SUN4", &id) && id == IVORY_KEYMAP_SUN_TYPE4);
    assert(ivory_keymap_parse_name("Mac", &id) && id == IVORY_KEYMAP_MAC_EXT);
    assert(ivory_keymap_parse_name("ascii", &id) && id == IVORY_KEYMAP_NXP_ASCII);
    assert(ivory_keymap_parse_name("SGI-IRIS", &id) && id == IVORY_KEYMAP_SGI_IRIS);
    assert(!ivory_keymap_parse_name(NULL, &id));
    assert(!ivory_keymap_parse_name("", &id));
    assert(!ivory_keymap_parse_name("unknown-kbd", &id));
}

static void test_xl1200_all_88_slb_keys_reachable(void) {
    bool seen[88];
    memset(seen, 0, sizeof(seen));

    for (uint32_t sc = 0; sc < 512U; ++sc) {
        int slb = ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, sc, false);
        if (slb >= 0) {
            assert(slb < 88);
            seen[slb] = true;
            /* xl1200 has no Shift dual-legends. */
            assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, sc, true) == slb);
        }
    }

    for (int slb = 0; slb < 88; ++slb) {
        assert(seen[slb]);
    }

    /* Spot-check key xl1200 bindings matching sdl_console.c 1:1. */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, SDL_SCANCODE_F1, false) == 0010);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, SDL_SCANCODE_F2, false) == 0060);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, SDL_SCANCODE_F4, false) == 0000);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, SDL_SCANCODE_RCTRL, false) == 0016);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_XL1200, SDL_SCANCODE_KP_MULTIPLY, false) == 0100);
}

static void test_nxp_profiles_and_shift_dual_legend(void) {
    /* Verify NXP1000 F-row dual legends. */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F1, false) == 0010);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F1, true)  == 0122);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F2, false) == 0050);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F2, true)  == 0123);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F3, false) == 0060);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F3, true)  == 0124);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F4, false) == 0126);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F4, true)  == 0007);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F9, false) == 0006);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F9, true)  == 0067);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F10, false) == 0125);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F10, true)  == 0121);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F11, false) == 0047);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_F11, true)  == 0017);

    /* Profile differences. */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NXP_DEFAULT, SDL_SCANCODE_LALT, false) == 0011);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NCD_N101,    SDL_SCANCODE_LALT, false) == 0003);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NCD_N101,    SDL_SCANCODE_APPLICATION, false) == 0036);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NDS,         SDL_SCANCODE_RALT, false) == 0005);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_NDS,         SDL_SCANCODE_INSERT, false) == 0057);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_SUN_TYPE4,   SDL_SCANCODE_RALT, false) == 0016);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_SUN_TYPE4,   SDL_SCANCODE_LGUI, false) == 0003);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_SUN_TYPE4,   SDL_SCANCODE_STOP, false) == 0027);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_SGI_IRIS,    SDL_SCANCODE_SCROLLLOCK, false) == 0007);

    /* Case 1: Shift held -> F1 down (plus suppressed host OS repeat) -> F1 up -> Shift up. */
    IvoryKeymapState km;
    PacketLog log = {0};
    ivory_keymap_init(&km, IVORY_KEYMAP_NXP_DEFAULT);

    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_F1,     true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_F1,     true,  true,  record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_F1,     false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, false, false, record_pkt, &log);

    assert(log.count == 6U);
    assert(log.pkts[0] == down_pkt(0030)); /* LShift down */
    assert(log.pkts[1] == up_pkt(0030));   /* LShift suppressed */
    assert(log.pkts[2] == down_pkt(0122)); /* Square down (repeat suppressed) */
    assert(log.pkts[3] == up_pkt(0122));   /* Square up */
    assert(log.pkts[4] == down_pkt(0030)); /* LShift restored */
    assert(log.pkts[5] == up_pkt(0030));   /* LShift released */

    /* Case 2: Shift held -> F1 down -> Shift released FIRST -> F1 up. */
    memset(&log, 0, sizeof(log));
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_F1,     true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_F1,     false, false, record_pkt, &log);

    assert(log.count == 4U);
    assert(log.pkts[0] == down_pkt(0030)); /* LShift down */
    assert(log.pkts[1] == up_pkt(0030));   /* LShift suppressed */
    assert(log.pkts[2] == down_pkt(0122)); /* Square down */
    assert(log.pkts[3] == up_pkt(0122));   /* Square up (no duplicate LShift up/down) */

    /* Case 3: release_all while Shift is suppressed must not emit duplicate Shift UP. */
    memset(&log, 0, sizeof(log));
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_F1,     true,  false, record_pkt, &log);
    ivory_keymap_release_all(&km, record_pkt, &log);

    assert(log.count == 4U);
    assert(log.pkts[0] == down_pkt(0030));
    assert(log.pkts[1] == up_pkt(0030));
    assert(log.pkts[2] == down_pkt(0122));
    assert(log.pkts[3] == up_pkt(0122));
}

static void test_pc_101_and_mac_ext(void) {
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_F1, false) == 0027); /* Abort */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_F5, false) == 0010); /* Select */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_F6, false) == 0077); /* Backspace */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_HOME, false) == 0047); /* Complete */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_PAGEDOWN, false) == 0057); /* Line */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_KP_1, false) == 0110);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_KP_1, true)  == 0017); /* End */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_KP_5, true)  == 0125); /* Clear-Input */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_PC_101, SDL_SCANCODE_KP_9, true)  == 0067); /* Page */

    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_ESCAPE, false) == 0010); /* Select */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_F1, false) == -1);
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_F6, false) == 0122); /* Square */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_F10, false) == 0120); /* Escape */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_F13, false) == 0000); /* Local */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_KP_MULTIPLY, false) == 0027); /* Abort */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_KP_ENTER, false) == 0006); /* Scroll */
    assert(ivory_keymap_scancode_to_slb(IVORY_KEYMAP_MAC_EXT, SDL_SCANCODE_NUMLOCKCLEAR, false) == 0125); /* Clear-Input */
}

static void test_nxp_ascii_prefix_and_oneshot(void) {
    IvoryKeymapState km;
    PacketLog log = {0};
    ivory_keymap_init(&km, IVORY_KEYMAP_NXP_ASCII);

    /* Ctrl+- arms prefix (no '-' packet emitted!), then A -> Abort (0027). */
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS, true,  false, record_pkt, &log);
    assert(km.ascii_prefix_armed);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS, false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL, false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_A,     true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_A,     false, false, record_pkt, &log);

    assert(!km.ascii_prefix_armed);
    assert(log.count == 4U);
    assert(log.pkts[0] == down_pkt(0013)); /* LCtrl down */
    assert(log.pkts[1] == up_pkt(0013));   /* LCtrl up */
    assert(log.pkts[2] == down_pkt(0027)); /* Abort down */
    assert(log.pkts[3] == up_pkt(0027));   /* Abort up */

    /* C-_ followed by @ (Shift+2) -> Select (0010) with Shift suppressed. */
    memset(&log, 0, sizeof(log));
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,  true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS,  true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS,  false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,  false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_2,      true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_2,      false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, false, false, record_pkt, &log);

    assert(log.count == 8U);
    assert(log.pkts[0] == down_pkt(0013));
    assert(log.pkts[1] == up_pkt(0013));
    assert(log.pkts[2] == down_pkt(0030)); /* Shift down */
    assert(log.pkts[3] == up_pkt(0030));   /* Shift suppressed */
    assert(log.pkts[4] == down_pkt(0010)); /* Select down */
    assert(log.pkts[5] == up_pkt(0010));   /* Select up */
    assert(log.pkts[6] == down_pkt(0030)); /* Shift restored */
    assert(log.pkts[7] == up_pkt(0030));   /* Shift released */

    /* One-shot Meta (Ctrl+[) + X -> Left-Meta down, X down, Left-Meta up, X up. */
    memset(&log, 0, sizeof(log));
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,       true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LEFTBRACKET, true,  false, record_pkt, &log);
    assert(km.ascii_oneshot_mods == 0x04U);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LEFTBRACKET, false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,       false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_X,           true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_X,           false, false, record_pkt, &log);

    assert(km.ascii_oneshot_mods == 0U);
    assert(log.count == 6U);
    assert(log.pkts[0] == down_pkt(0013));
    assert(log.pkts[1] == up_pkt(0013));
    assert(log.pkts[2] == down_pkt(0003)); /* Left-Meta down */
    assert(log.pkts[3] == down_pkt(0031)); /* X down */
    assert(log.pkts[4] == up_pkt(0003));   /* Left-Meta up */
    assert(log.pkts[5] == up_pkt(0031));   /* X up */

    /* Remaining one-shots: Ctrl+6 (Ctrl), Ctrl+] (Super), Ctrl+\ (Hyper), Ctrl+Shift+2 (Shift). */
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,        true,  false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_6,            true,  false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_6,            false, false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_RIGHTBRACKET, true,  false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_RIGHTBRACKET, false, false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_BACKSLASH,    true,  false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_BACKSLASH,    false, false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT,       true,  false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_2,            true,  false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_2,            false, false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT,       false, false, NULL, NULL);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,        false, false, NULL, NULL);
    assert(km.ascii_oneshot_mods == (0x01U | 0x02U | 0x08U | 0x10U));

    memset(&log, 0, sizeof(log));
    ivory_keymap_handle_key(&km, SDL_SCANCODE_Z, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_Z, false, false, record_pkt, &log);
    assert(km.ascii_oneshot_mods == 0U);
    assert(log.count == 10U);
    assert(log.pkts[0] == down_pkt(0030)); /* Shift */
    assert(log.pkts[1] == down_pkt(0013)); /* Ctrl */
    assert(log.pkts[2] == down_pkt(0012)); /* Super */
    assert(log.pkts[3] == down_pkt(0002)); /* Hyper */
    assert(log.pkts[4] == down_pkt(0020)); /* Z down */
    assert(log.pkts[5] == up_pkt(0002));
    assert(log.pkts[6] == up_pkt(0012));
    assert(log.pkts[7] == up_pkt(0013));
    assert(log.pkts[8] == up_pkt(0030));
    assert(log.pkts[9] == up_pkt(0020));   /* Z up */

    /* C-_ _ (Shift+-) arms one-shot Symbol (0x20) + Q -> Left-Symbol wraps Q. */
    memset(&log, 0, sizeof(log));
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,  true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS,  true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS,  false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LCTRL,  false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS,  true,  false, record_pkt, &log);
    assert(km.ascii_oneshot_mods == 0x20U);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_MINUS,  false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_LSHIFT, false, false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_Q,      true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_Q,      false, false, record_pkt, &log);

    assert(km.ascii_oneshot_mods == 0U);
    assert(log.count == 8U);
    assert(log.pkts[0] == down_pkt(0013));
    assert(log.pkts[1] == up_pkt(0013));
    assert(log.pkts[2] == down_pkt(0030));
    assert(log.pkts[3] == up_pkt(0030));
    assert(log.pkts[4] == down_pkt(0011)); /* Left-Symbol down */
    assert(log.pkts[5] == down_pkt(0071)); /* Q down */
    assert(log.pkts[6] == up_pkt(0011));   /* Left-Symbol up */
    assert(log.pkts[7] == up_pkt(0071));   /* Q up */
}

static void test_profile_switch_releases_held_keys(void) {
    IvoryKeymapState km;
    PacketLog log = {0};
    ivory_keymap_init(&km, IVORY_KEYMAP_XL1200);

    ivory_keymap_handle_key(&km, SDL_SCANCODE_A, true, false, record_pkt, &log);
    ivory_keymap_set_profile(&km, IVORY_KEYMAP_MAC_EXT, record_pkt, &log);

    assert(km.profile == IVORY_KEYMAP_MAC_EXT);
    assert(log.count == 2U);
    assert(log.pkts[0] == down_pkt(0051));
    assert(log.pkts[1] == up_pkt(0051));
    assert(km.pressed_slb[SDL_SCANCODE_A] == -1);
}

static void test_typematic_repeat_suppression(void) {
    IvoryKeymapState km;
    PacketLog log = {0};
    ivory_keymap_init(&km, IVORY_KEYMAP_XL1200);

    /* Authentic SLB: OS key-repeat events (is_repeat=true) must NOT emit duplicate KEY-DOWN. */
    ivory_keymap_handle_key(&km, SDL_SCANCODE_A, true,  false, record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_A, true,  true,  record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_A, true,  true,  record_pkt, &log);
    ivory_keymap_handle_key(&km, SDL_SCANCODE_A, false, false, record_pkt, &log);

    assert(log.count == 2U);
    assert(log.pkts[0] == down_pkt(0051));
    assert(log.pkts[1] == up_pkt(0051));
}

int main(void) {
    test_metadata_and_parse();
    test_xl1200_all_88_slb_keys_reachable();
    test_nxp_profiles_and_shift_dual_legend();
    test_pc_101_and_mac_ext();
    test_nxp_ascii_prefix_and_oneshot();
    test_profile_switch_releases_held_keys();
    test_typematic_repeat_suppression();
    printf("test_keymap: all tests passed!\n");
    return 0;
}
