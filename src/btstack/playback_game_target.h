// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_GAME_TARGET_H
#define AIRPODS_PLAYBACK_GAME_TARGET_H

#include <stdbool.h>
#include <stdint.h>

#define PLAYBACK_GAME_DEFAULT_MS 60u

static inline bool playback_game_low_target(uint16_t ms) {
    return ms == 15u || ms == 30u || ms == 60u;
}

#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
#define PLAYBACK_GAME_STEADY_PACING 1
#else
#define PLAYBACK_GAME_STEADY_PACING 0
#endif

// Sender recovery thresholds are independent of the selected receiver buffer.
#define PLAYBACK_GAME_DEFICIT_MS 30u
#define PLAYBACK_GAME_TRANSPORT_BUDGET_MS 60u

#endif
