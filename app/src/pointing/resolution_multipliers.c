/*
 * Copyright (c) 2024 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/pointing/resolution_multipliers.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

static struct zmk_pointing_resolution_multipliers multipliers[ZMK_ENDPOINT_COUNT] = {
    [0 ... ZMK_ENDPOINT_COUNT - 1] =
        {
            .wheel = 15,
            .hor_wheel = 15,
        },
};

struct zmk_pointing_resolution_multipliers
zmk_pointing_resolution_multipliers_get_current_profile(void) {
    return zmk_pointing_resolution_multipliers_get_profile(zmk_endpoint_get_selected());
}

struct zmk_pointing_resolution_multipliers
zmk_pointing_resolution_multipliers_get_profile(struct zmk_endpoint_instance endpoint) {
    const int profile = zmk_endpoint_instance_to_index(endpoint);
    return multipliers[profile];
}

void zmk_pointing_resolution_multipliers_set_profile(struct zmk_pointing_resolution_multipliers m,
                                                     struct zmk_endpoint_instance endpoint) {
    int profile = zmk_endpoint_instance_to_index(endpoint);

    // This write is not happening on the main thread. To prevent potential data races, every
    // operation involving hid_indicators must be atomic. Currently, each function either reads
    // or writes only one entry at a time, so it is safe to do these operations without a lock.
    multipliers[profile] = m;
}

/*
 * Diagnostic ring log (see resolution_multipliers.h). Observation
 * only; remove together with the header declarations and the call
 * sites in hog.c, usb_hid.c and ble.c once the sleep/resume scroll
 * jump mechanism is identified.
 */
#define RESOLUTION_DIAG_RING_SIZE 32

enum resolution_diag_kind {
    RESOLUTION_DIAG_WRITE,
    RESOLUTION_DIAG_READ,
    RESOLUTION_DIAG_CONNECTED,
    RESOLUTION_DIAG_DISCONNECTED,
    RESOLUTION_DIAG_SECURITY,
};

struct resolution_diag_entry {
    uint32_t seq;      /* 1-based sequence number, never reused */
    int64_t uptime_ms; /* k_uptime_get() at recording time */
    uint8_t kind;      /* enum resolution_diag_kind */
    uint8_t transport; /* enum zmk_transport */
    int8_t profile;    /* BLE profile index, -1 = unknown / n/a */
    int8_t role;       /* bt_conn role for BLE events, -1 = unknown */
    int8_t level;      /* security level, -1 = n/a */
    int16_t code;      /* connect err / disconnect reason / security err */
    int8_t old_wheel;  /* WRITE: value before; others: held value, -1 = unknown */
    int8_t old_hwheel;
    int8_t new_wheel; /* WRITE: value after; others: same as old_* */
    int8_t new_hwheel;
};

static struct resolution_diag_entry resolution_diag_ring[RESOLUTION_DIAG_RING_SIZE];
static uint32_t resolution_diag_total;
static K_MUTEX_DEFINE(resolution_diag_lock);

static void resolution_diag_record(struct resolution_diag_entry entry) {
    entry.seq = ++resolution_diag_total;
    entry.uptime_ms = k_uptime_get();
    resolution_diag_ring[(entry.seq - 1) % RESOLUTION_DIAG_RING_SIZE] = entry;
}

/* Held values for a BLE profile, or -1/-1 when the profile is unknown. */
static void resolution_diag_held_ble(int profile, int8_t *wheel, int8_t *hwheel) {
    if (profile < 0) {
        *wheel = -1;
        *hwheel = -1;
        return;
    }
    struct zmk_endpoint_instance endpoint = {
        .transport = ZMK_TRANSPORT_BLE,
        .ble = {.profile_index = profile},
    };
    struct zmk_pointing_resolution_multipliers held =
        zmk_pointing_resolution_multipliers_get_profile(endpoint);
    *wheel = (int8_t)held.wheel;
    *hwheel = (int8_t)held.hor_wheel;
}

void zmk_pointing_resolution_diag_log_read(struct zmk_endpoint_instance endpoint) {
    struct zmk_pointing_resolution_multipliers held =
        zmk_pointing_resolution_multipliers_get_profile(endpoint);

    struct resolution_diag_entry entry = {
        .kind = RESOLUTION_DIAG_READ,
        .transport = (uint8_t)endpoint.transport,
        .profile = endpoint.transport == ZMK_TRANSPORT_BLE
                       ? (int8_t)endpoint.ble.profile_index
                       : -1,
        .role = -1,
        .level = -1,
        .code = 0,
        .old_wheel = (int8_t)held.wheel,
        .old_hwheel = (int8_t)held.hor_wheel,
        .new_wheel = (int8_t)held.wheel,
        .new_hwheel = (int8_t)held.hor_wheel,
    };

    k_mutex_lock(&resolution_diag_lock, K_FOREVER);
    resolution_diag_record(entry);
    k_mutex_unlock(&resolution_diag_lock);
}

void zmk_pointing_resolution_diag_log_ble(enum zmk_pointing_resolution_diag_event event,
                                          int profile, int code, int level, int role) {
    uint8_t kind;
    switch (event) {
    case ZMK_POINTING_RESOLUTION_DIAG_READ:
        kind = RESOLUTION_DIAG_READ;
        break;
    case ZMK_POINTING_RESOLUTION_DIAG_BLE_CONNECTED:
        kind = RESOLUTION_DIAG_CONNECTED;
        break;
    case ZMK_POINTING_RESOLUTION_DIAG_BLE_DISCONNECTED:
        kind = RESOLUTION_DIAG_DISCONNECTED;
        break;
    case ZMK_POINTING_RESOLUTION_DIAG_BLE_SECURITY_CHANGED:
        kind = RESOLUTION_DIAG_SECURITY;
        break;
    default:
        return;
    }

    int8_t held_wheel;
    int8_t held_hwheel;
    resolution_diag_held_ble(profile, &held_wheel, &held_hwheel);

    struct resolution_diag_entry entry = {
        .kind = kind,
        .transport = ZMK_TRANSPORT_BLE,
        .profile = (int8_t)profile,
        .role = (int8_t)role,
        .level = (int8_t)level,
        .code = (int16_t)code,
        .old_wheel = held_wheel,
        .old_hwheel = held_hwheel,
        .new_wheel = held_wheel,
        .new_hwheel = held_hwheel,
    };

    k_mutex_lock(&resolution_diag_lock, K_FOREVER);
    resolution_diag_record(entry);
    k_mutex_unlock(&resolution_diag_lock);
}

/*
 * Advertising diagnostic ring log (see resolution_multipliers.h).
 * Separate 64-entry ring so advertising events do not evict the
 * resolution-multiplier history above. Observation only; remove
 * together with the header declarations and the ble.c call sites
 * once the advertising-after-profile-switch mechanism is
 * identified.
 */
#define ADV_DIAG_RING_SIZE 64

struct adv_diag_entry {
    uint32_t seq;
    int64_t uptime_ms;
    uint8_t src;    /* enum zmk_adv_diag_src */
    int8_t profile; /* active profile index */
    uint8_t flags;  /* ZMK_ADV_DIAG_FLAG_* bits */
    int8_t desired; /* advertising_type or -1 */
    int8_t cur_before;
    int8_t cur_after;
    uint8_t action; /* enum zmk_adv_diag_action */
    int16_t err;    /* bt_le_adv_start/stop return value */
    int16_t code;   /* connect err / disconnect reason / select index / enable */
};

static struct adv_diag_entry adv_diag_ring[ADV_DIAG_RING_SIZE];
static uint32_t adv_diag_total;

void zmk_pointing_adv_diag_log(uint8_t src, int profile, uint8_t flags, int desired,
                               int cur_before, int cur_after, uint8_t action, int err,
                               int code) {
    k_mutex_lock(&resolution_diag_lock, K_FOREVER);
    struct adv_diag_entry *e = &adv_diag_ring[adv_diag_total % ADV_DIAG_RING_SIZE];
    e->seq = ++adv_diag_total;
    e->uptime_ms = k_uptime_get();
    e->src = src;
    e->profile = (int8_t)profile;
    e->flags = flags;
    e->desired = (int8_t)desired;
    e->cur_before = (int8_t)cur_before;
    e->cur_after = (int8_t)cur_after;
    e->action = action;
    e->err = (int16_t)err;
    e->code = (int16_t)code;
    k_mutex_unlock(&resolution_diag_lock);
}

static const char *resolution_diag_transport_str(uint8_t transport) {
    switch (transport) {
    case ZMK_TRANSPORT_USB:
        return "usb";
    case ZMK_TRANSPORT_BLE:
        return "ble";
    default:
        return "none";
    }
}

/* Append formatted text; returns the new length, clamped to len - 1. */
static int resolution_diag_append(char *buf, size_t len, int pos, const char *fmt, ...) {
    if (pos < 0 || (size_t)pos >= len) {
        return pos;
    }
    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(buf + pos, len - (size_t)pos, fmt, args);
    va_end(args);
    if (written < 0) {
        return pos;
    }
    pos += written;
    if ((size_t)pos >= len) {
        pos = (int)len - 1;
    }
    return pos;
}

int zmk_pointing_resolution_diag_format(char *buf, size_t len) {
    if (buf == NULL || len == 0) {
        return 0;
    }
    buf[0] = '\0';

    k_mutex_lock(&resolution_diag_lock, K_FOREVER);

    /* Header: total event count and currently held values. No
     * current-time field, so the text only changes when an event is
     * recorded (the display app logs on change). */
    int pos = resolution_diag_append(buf, len, 0, "resdiag v1 total=%u held",
                                     resolution_diag_total);
    struct zmk_endpoint_instance usb_endpoint = {.transport = ZMK_TRANSPORT_USB};
    struct zmk_pointing_resolution_multipliers usb_held =
        zmk_pointing_resolution_multipliers_get_profile(usb_endpoint);
    pos = resolution_diag_append(buf, len, pos, " usb=%u/%u", usb_held.wheel,
                                 usb_held.hor_wheel);
#if IS_ENABLED(CONFIG_BT)
    for (int profile = 0; profile < ZMK_BLE_PROFILE_COUNT; profile++) {
        int8_t wheel;
        int8_t hwheel;
        resolution_diag_held_ble(profile, &wheel, &hwheel);
        pos = resolution_diag_append(buf, len, pos, " ble%d=%d/%d", profile, wheel, hwheel);
    }
#endif
    pos = resolution_diag_append(buf, len, pos, ";");

    uint32_t count = resolution_diag_total < RESOLUTION_DIAG_RING_SIZE
                         ? resolution_diag_total
                         : RESOLUTION_DIAG_RING_SIZE;
    uint32_t first_seq = resolution_diag_total - count + 1;
    for (uint32_t seq = first_seq; seq <= resolution_diag_total; seq++) {
        const struct resolution_diag_entry *e =
            &resolution_diag_ring[(seq - 1) % RESOLUTION_DIAG_RING_SIZE];
        pos = resolution_diag_append(buf, len, pos, " #%u t=%lld", e->seq,
                                     (long long)e->uptime_ms);
        switch (e->kind) {
        case RESOLUTION_DIAG_WRITE:
            pos = resolution_diag_append(buf, len, pos, " W %s p=%d %d/%d->%d/%d;",
                                         resolution_diag_transport_str(e->transport), e->profile,
                                         e->old_wheel, e->old_hwheel, e->new_wheel,
                                         e->new_hwheel);
            break;
        case RESOLUTION_DIAG_READ:
            pos = resolution_diag_append(buf, len, pos, " R %s p=%d held=%d/%d;",
                                         resolution_diag_transport_str(e->transport), e->profile,
                                         e->old_wheel, e->old_hwheel);
            break;
        case RESOLUTION_DIAG_CONNECTED:
            pos = resolution_diag_append(buf, len, pos, " C p=%d role=%d err=%d held=%d/%d;",
                                         e->profile, e->role, e->code, e->old_wheel,
                                         e->old_hwheel);
            break;
        case RESOLUTION_DIAG_DISCONNECTED:
            pos = resolution_diag_append(buf, len, pos,
                                         " D p=%d role=%d reason=0x%02x held=%d/%d;", e->profile,
                                         e->role, (unsigned)e->code, e->old_wheel,
                                         e->old_hwheel);
            break;
        case RESOLUTION_DIAG_SECURITY:
            pos = resolution_diag_append(buf, len, pos,
                                         " S p=%d role=%d lvl=%d err=%d held=%d/%d;", e->profile,
                                         e->role, e->level, e->code, e->old_wheel,
                                         e->old_hwheel);
            break;
        default:
            pos = resolution_diag_append(buf, len, pos, " ? kind=%u;", e->kind);
            break;
        }
    }

    /* Advertising diagnostic ring, appended to the same snapshot.
     * Compact form, oldest first:
     *   advdiag total=<n>; #<seq> t=<ms> <src> p=<profile>
     *   f=<flags hex> des=<desired> cur=<before>-><after>
     *   act=<action> err=<err> code=<code>;
     * src: U=update_advertising C=connected D=disconnected
     *      S=profile select G=set directed advertising.
     * flags bits: 01 open, 02 connected, 04 directed, 08 waiting,
     *      10 burst. des/cur: 0 none, 1 directed, 2 connectable,
     *      -1 n/a. act: 0 none, 1 stop, 2 start, 3 start directed,
     *      4 directed skipped (host conn exists), 5 stop+start. */
    pos = resolution_diag_append(buf, len, pos, " advdiag total=%u;", adv_diag_total);
    uint32_t adv_count = adv_diag_total < ADV_DIAG_RING_SIZE ? adv_diag_total
                                                             : ADV_DIAG_RING_SIZE;
    uint32_t adv_first_seq = adv_diag_total - adv_count + 1;
    static const char adv_diag_src_chars[] = "UCDSG";
    for (uint32_t seq = adv_first_seq; seq <= adv_diag_total; seq++) {
        const struct adv_diag_entry *e = &adv_diag_ring[(seq - 1) % ADV_DIAG_RING_SIZE];
        char src = e->src < sizeof(adv_diag_src_chars) - 1 ? adv_diag_src_chars[e->src] : '?';
        pos = resolution_diag_append(
            buf, len, pos, " #%u t=%lld %c p=%d f=%02x des=%d cur=%d->%d act=%u err=%d code=%d;",
            e->seq, (long long)e->uptime_ms, src, e->profile, e->flags, e->desired,
            e->cur_before, e->cur_after, e->action, e->err, e->code);
    }

    k_mutex_unlock(&resolution_diag_lock);
    return pos;
}

void zmk_pointing_resolution_multipliers_process_report(
    struct zmk_hid_mouse_resolution_feature_report_body *report,
    struct zmk_endpoint_instance endpoint) {
    struct zmk_pointing_resolution_multipliers old_vals =
        zmk_pointing_resolution_multipliers_get_profile(endpoint);
    struct zmk_pointing_resolution_multipliers vals = {
        .wheel = report->wheel_res,
        .hor_wheel = report->hwheel_res,
    };
    zmk_pointing_resolution_multipliers_set_profile(vals, endpoint);

    /* Diagnostic recording only; the values above are applied exactly
     * as before. */
    struct resolution_diag_entry entry = {
        .kind = RESOLUTION_DIAG_WRITE,
        .transport = (uint8_t)endpoint.transport,
        .profile = endpoint.transport == ZMK_TRANSPORT_BLE
                       ? (int8_t)endpoint.ble.profile_index
                       : -1,
        .role = -1,
        .level = -1,
        .code = 0,
        .old_wheel = (int8_t)old_vals.wheel,
        .old_hwheel = (int8_t)old_vals.hor_wheel,
        .new_wheel = (int8_t)vals.wheel,
        .new_hwheel = (int8_t)vals.hor_wheel,
    };
    k_mutex_lock(&resolution_diag_lock, K_FOREVER);
    resolution_diag_record(entry);
    k_mutex_unlock(&resolution_diag_lock);

    LOG_DBG("Update resolution multipliers: endpoint=%d, wheel=%d, hor_wheel=%d",
            endpoint.transport, vals.wheel, vals.hor_wheel);
}
