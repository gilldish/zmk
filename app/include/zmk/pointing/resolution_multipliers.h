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
