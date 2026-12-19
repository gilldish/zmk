/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * Double-tap-hold behavior.
 *
 * Unlike tap-dance, which waits for the tap count to be decided before
 * invoking any binding, this behavior invokes the first binding
 * immediately on the first press. If the key is released within the
 * tapping term and pressed again within the tapping term after that
 * release, the second binding is invoked for as long as the second
 * press is held.
 *
 * Intended use (LiNEA40): hold once for the scroll layer with no
 * decision delay, tap-then-hold for the snipe layer.
 *
 * State machine per key position:
 *   FREE --press--> FIRST_HELD (invoke bindings[0] press)
 *   FIRST_HELD --release within term--> WAITING (invoke bindings[0] release)
 *   FIRST_HELD --release after term--> FREE (invoke bindings[0] release)
 *   WAITING --press--> SECOND_HELD (invoke bindings[1] press)
 *   WAITING --term expires--> FREE
 *   SECOND_HELD --release--> FREE (invoke bindings[1] release)
 */

#define DT_DRV_COMPAT zmk_behavior_double_tap_hold

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zephyr/logging/log.h>
#include <zmk/behavior.h>
#include <zmk/keymap.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#define ZMK_BHV_DOUBLE_TAP_HOLD_MAX_HELD CONFIG_ZMK_BEHAVIOR_DOUBLE_TAP_HOLD_MAX_HELD
#define ZMK_BHV_DOUBLE_TAP_HOLD_POSITION_FREE UINT32_MAX

struct behavior_double_tap_hold_config {
    uint32_t tapping_term_ms;
    const struct zmk_behavior_binding *behaviors;
};

enum double_tap_hold_state {
    DTH_FREE,
    DTH_FIRST_HELD,
    DTH_WAITING,
    DTH_SECOND_HELD,
};

struct active_double_tap_hold {
    enum double_tap_hold_state state;
    uint32_t position;
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    uint8_t source;
#endif
    const struct behavior_double_tap_hold_config *config;
    int64_t press_timestamp;
    uint32_t generation;
    struct k_work_delayable wait_timer;
};

static struct active_double_tap_hold active_slots[ZMK_BHV_DOUBLE_TAP_HOLD_MAX_HELD];

static struct active_double_tap_hold *find_slot(uint32_t position) {
    for (int i = 0; i < ZMK_BHV_DOUBLE_TAP_HOLD_MAX_HELD; i++) {
        if (active_slots[i].state != DTH_FREE && active_slots[i].position == position) {
            return &active_slots[i];
        }
    }
    return NULL;
}

static struct active_double_tap_hold *alloc_slot(void) {
    for (int i = 0; i < ZMK_BHV_DOUBLE_TAP_HOLD_MAX_HELD; i++) {
        if (active_slots[i].state == DTH_FREE) {
            return &active_slots[i];
        }
    }
    return NULL;
}

static int invoke(struct active_double_tap_hold *slot, int index, int64_t timestamp,
                  bool pressed) {
    struct zmk_behavior_binding binding = slot->config->behaviors[index];
    struct zmk_behavior_binding_event event = {
        .position = slot->position,
        .timestamp = timestamp,
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
        .source = slot->source,
#endif
    };
    return zmk_behavior_invoke_binding(&binding, event, pressed);
}

static void wait_timer_handler(struct k_work *item) {
    struct k_work_delayable *d_work = k_work_delayable_from_work(item);
    struct active_double_tap_hold *slot =
        CONTAINER_OF(d_work, struct active_double_tap_hold, wait_timer);
    if (slot->state != DTH_WAITING) {
        /* A second press (or a reuse of this slot) already superseded
         * this timer; nothing to expire. */
        return;
    }
    LOG_DBG("double-tap-hold wait expired at position %d", slot->position);
    slot->state = DTH_FREE;
    slot->position = ZMK_BHV_DOUBLE_TAP_HOLD_POSITION_FREE;
}

static int on_binding_pressed(struct zmk_behavior_binding *binding,
                              struct zmk_behavior_binding_event event) {
    const struct device *dev = zmk_behavior_get_binding(binding->behavior_dev);
    const struct behavior_double_tap_hold_config *cfg = dev->config;
    struct active_double_tap_hold *slot = find_slot(event.position);

    if (slot != NULL && slot->state == DTH_WAITING) {
        /* Second press within the wait window: switch to bindings[1].
         * Cancel the wait timer; if it is already running, its handler
         * sees state != DTH_WAITING and does nothing. */
        k_work_cancel_delayable(&slot->wait_timer);
        slot->state = DTH_SECOND_HELD;
        slot->press_timestamp = event.timestamp;
        slot->generation++;
        LOG_DBG("double-tap-hold second press at position %d", event.position);
        return invoke(slot, 1, event.timestamp, true);
    }

    if (slot != NULL) {
        /* Duplicate press while already held; ignore. */
        LOG_DBG("double-tap-hold duplicate press at position %d", event.position);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    slot = alloc_slot();
    if (slot == NULL) {
        LOG_ERR("Unable to create double-tap-hold. Insufficient slots.");
        return ZMK_BEHAVIOR_OPAQUE;
    }

    slot->state = DTH_FIRST_HELD;
    slot->position = event.position;
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    slot->source = event.source;
#endif
    slot->config = cfg;
    slot->press_timestamp = event.timestamp;
    slot->generation++;
    LOG_DBG("double-tap-hold first press at position %d", event.position);
    return invoke(slot, 0, event.timestamp, true);
}

static int on_binding_released(struct zmk_behavior_binding *binding,
                               struct zmk_behavior_binding_event event) {
    struct active_double_tap_hold *slot = find_slot(event.position);
    if (slot == NULL) {
        LOG_DBG("double-tap-hold release with no active slot at position %d", event.position);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    switch (slot->state) {
    case DTH_FIRST_HELD: {
        int ret = invoke(slot, 0, event.timestamp, false);
        int64_t held_ms = event.timestamp - slot->press_timestamp;
        if (held_ms <= (int64_t)slot->config->tapping_term_ms) {
            slot->state = DTH_WAITING;
            slot->generation++;
            k_work_schedule(&slot->wait_timer,
                            K_MSEC(slot->config->tapping_term_ms));
            LOG_DBG("double-tap-hold waiting for second press at position %d",
                    event.position);
        } else {
            slot->state = DTH_FREE;
            slot->position = ZMK_BHV_DOUBLE_TAP_HOLD_POSITION_FREE;
        }
        return ret;
    }
    case DTH_SECOND_HELD: {
        int ret = invoke(slot, 1, event.timestamp, false);
        slot->state = DTH_FREE;
        slot->position = ZMK_BHV_DOUBLE_TAP_HOLD_POSITION_FREE;
        return ret;
    }
    default:
        /* Release while WAITING (should not happen) or FREE: ignore. */
        LOG_DBG("double-tap-hold unexpected release at position %d state %d", event.position,
                slot->state);
        return ZMK_BEHAVIOR_OPAQUE;
    }
}

static const struct behavior_driver_api behavior_double_tap_hold_driver_api = {
    .binding_pressed = on_binding_pressed,
    .binding_released = on_binding_released,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

static int behavior_double_tap_hold_init(const struct device *dev) {
    static bool init_first_run = true;
    if (init_first_run) {
        for (int i = 0; i < ZMK_BHV_DOUBLE_TAP_HOLD_MAX_HELD; i++) {
            active_slots[i].state = DTH_FREE;
            active_slots[i].position = ZMK_BHV_DOUBLE_TAP_HOLD_POSITION_FREE;
            k_work_init_delayable(&active_slots[i].wait_timer, wait_timer_handler);
        }
    }
    init_first_run = false;
    return 0;
}

#define _TRANSFORM_ENTRY(idx, node) ZMK_KEYMAP_EXTRACT_BINDING(idx, node)

#define TRANSFORMED_BINDINGS(node)                                                                 \
    { LISTIFY(DT_INST_PROP_LEN(node, bindings), _TRANSFORM_ENTRY, (, ), DT_DRV_INST(node)) }

#define DTH_INST(n)                                                                                \
    BUILD_ASSERT(DT_INST_PROP_LEN(n, bindings) == 2,                                               \
                 "double-tap-hold requires exactly two bindings");                                 \
    static const struct zmk_behavior_binding                                                       \
        behavior_double_tap_hold_config_##n##_bindings[DT_INST_PROP_LEN(n, bindings)] =            \
            TRANSFORMED_BINDINGS(n);                                                               \
    static const struct behavior_double_tap_hold_config behavior_double_tap_hold_config_##n = {    \
        .tapping_term_ms = DT_INST_PROP_OR(n, tapping_term_ms, 250),                               \
        .behaviors = behavior_double_tap_hold_config_##n##_bindings};                              \
    BEHAVIOR_DT_INST_DEFINE(n, behavior_double_tap_hold_init, NULL, NULL,                          \
                            &behavior_double_tap_hold_config_##n, POST_KERNEL,                     \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,                                   \
                            &behavior_double_tap_hold_driver_api);

DT_INST_FOREACH_STATUS_OKAY(DTH_INST)

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
