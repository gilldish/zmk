/*
 * Copyright (c) 2024 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <zmk/hid.h>
#include <zmk/endpoints.h>

struct zmk_pointing_resolution_multipliers {
    uint8_t wheel;
    uint8_t hor_wheel;
};

struct zmk_pointing_resolution_multipliers
zmk_pointing_resolution_multipliers_get_current_profile(void);
struct zmk_pointing_resolution_multipliers
zmk_pointing_resolution_multipliers_get_profile(struct zmk_endpoint_instance endpoint);
void zmk_pointing_resolution_multipliers_set_profile(
    struct zmk_pointing_resolution_multipliers multipliers, struct zmk_endpoint_instance endpoint);

void zmk_pointing_resolution_multipliers_process_report(
    struct zmk_hid_mouse_resolution_feature_report_body *report,
    struct zmk_endpoint_instance endpoint);

/*
 * Diagnostic ring log for the BLE smooth-scroll jump investigation
 * (2026-12-15): after Windows sleep/resume, scrolling sometimes jumps
 * ~16x. The open question is whether Windows rewrites the Resolution
 * Multiplier feature report on reconnect, so this records, with
 * timestamps, every multiplier feature-report write (in
 * process_report above) and read (logged explicitly by the hog.c /
 * usb_hid.c read handlers), plus Bluetooth connect / disconnect /
 * security-changed events (logged by ble.c), together with the held
 * multiplier values. Observation only: it changes no multiplier
 * initial values, scaling, or any other behavior.
 *
 * The config side (LiNEA40 layer-probe f5 characteristic) exposes
 * zmk_pointing_resolution_diag_format() so the display app can log
 * the snapshot. Remove this whole block, the recording code in
 * resolution_multipliers.c, and the call sites in hog.c, usb_hid.c
 * and ble.c once the mechanism is identified.
 */
enum zmk_pointing_resolution_diag_event {
    ZMK_POINTING_RESOLUTION_DIAG_READ,
    ZMK_POINTING_RESOLUTION_DIAG_BLE_CONNECTED,
    ZMK_POINTING_RESOLUTION_DIAG_BLE_DISCONNECTED,
    ZMK_POINTING_RESOLUTION_DIAG_BLE_SECURITY_CHANGED,
};

/* Record a feature-report read for a known endpoint (held values are
 * looked up from the endpoint). */
void zmk_pointing_resolution_diag_log_read(struct zmk_endpoint_instance endpoint);

/*
 * Record a Bluetooth-side event. profile is the resolved BLE profile
 * index, or -1 when it could not be resolved (e.g. the split
 * peripheral link). code is the connect error / disconnect reason /
 * security error depending on event; level is the security level for
 * SECURITY_CHANGED and -1 otherwise. role is the bt_conn role
 * (0 = central, 1 = peripheral) or -1 when unknown. Held multiplier
 * values for the profile are recorded when profile >= 0.
 */
void zmk_pointing_resolution_diag_log_ble(enum zmk_pointing_resolution_diag_event event,
                                          int profile, int code, int level, int role);

/* Format the ring log (oldest first) plus current held values into
 * buf as compact text. Returns the number of bytes written,
 * excluding the terminating NUL. */
int zmk_pointing_resolution_diag_format(char *buf, size_t len);

/*
 * Advertising diagnostic ring log (2026-12-18): after a BT1->BT0
 * profile switch, connectable advertising at the normal interval
 * keeps running even though the Windows host connection is
 * established (reproducible; cleared by power cycling; Studio
 * unlock not pressed). Candidates: update_advertising() judging
 * the active profile as not connected, bt_le_adv_stop() failing,
 * or directed_advertising_enabled being on. This records, with
 * timestamps, every update_advertising() decision plus
 * connect/disconnect/profile-select/directed-advertising-set
 * events, in a separate 64-entry ring appended to the same f5
 * text snapshot (no GATT change). Observation only: no behavior
 * change. Remove together with the recording code in
 * resolution_multipliers.c and the call sites in ble.c once the
 * mechanism is identified.
 */
enum zmk_adv_diag_src {
    ZMK_ADV_DIAG_UPDATE,   /* update_advertising() decision */
    ZMK_ADV_DIAG_CONNECTED,
    ZMK_ADV_DIAG_DISCONNECTED,
    ZMK_ADV_DIAG_PROF_SELECT,
    ZMK_ADV_DIAG_DIR_SET, /* zmk_ble_set_directed_advertising() */
};

/* Flag bits recorded with every entry. */
#define ZMK_ADV_DIAG_FLAG_OPEN (1 << 0)      /* active profile is open */
#define ZMK_ADV_DIAG_FLAG_CONNECTED (1 << 1) /* active profile judged connected */
#define ZMK_ADV_DIAG_FLAG_DIRECTED (1 << 2)  /* directed_advertising_enabled */
#define ZMK_ADV_DIAG_FLAG_WAITING (1 << 3)   /* keypress_reconnect_waiting */
#define ZMK_ADV_DIAG_FLAG_BURST (1 << 4)     /* keypress_reconnect_burst */
#define ZMK_ADV_DIAG_FLAG_BOOT_BURST (1 << 5) /* burst is the boot-time burst */

/* Action taken by update_advertising() (ZMK_ADV_DIAG_UPDATE only). */
enum zmk_adv_diag_action {
    ZMK_ADV_DIAG_ACT_NONE,     /* no start/stop issued */
    ZMK_ADV_DIAG_ACT_STOP,     /* bt_le_adv_stop() */
    ZMK_ADV_DIAG_ACT_START,    /* bt_le_adv_start() open advertising */
    ZMK_ADV_DIAG_ACT_START_DIR, /* bt_le_adv_start() directed */
    ZMK_ADV_DIAG_ACT_DIR_SKIP, /* directed start skipped: host conn exists */
    ZMK_ADV_DIAG_ACT_STOP_START, /* stop then start (either kind) */
};

/*
 * Record one advertising diagnostic entry. profile is the active
 * profile index. desired/cur_before/cur_after are advertising_type
 * values (0 = none, 1 = directed, 2 = connectable) or -1 when not
 * applicable. err is the bt_le_adv_start/stop return value for
 * UPDATE entries (0 when no call was made or it succeeded), and
 * code carries the connect err / disconnect reason / selected
 * profile index / directed enable value for the other sources.
 */
void zmk_pointing_adv_diag_log(uint8_t src, int profile, uint8_t flags, int desired,
                               int cur_before, int cur_after, uint8_t action, int err,
                               int code);
