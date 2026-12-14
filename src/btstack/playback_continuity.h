// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_CONTINUITY_H
#define AIRPODS_PLAYBACK_CONTINUITY_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t last_us, deficit_us, over_budget_since_us;
    uint32_t generation, session; // Source epoch and control connection that own this clock.
    bool armed, over_budget, unrepaid;
} playback_continuity_t;

static inline void playback_continuity_reset(playback_continuity_t *state) {
    *state = (playback_continuity_t){0};
}

// Short stalls can cumulatively exhaust the receiver even without one long gap.
// Extra packets repay the deficit; timely steady playback cannot repay lost time.
static inline bool playback_continuity_sent_guarded(playback_continuity_t *state,
    uint32_t now_us, uint32_t packet_us, uint32_t reserve_us, uint32_t catchup_us) {
    state->unrepaid = false;
    if (!state->armed) {
        state->armed = true;
        state->last_us = now_us;
        return false;
    }
    uint32_t previous_us = state->deficit_us;
    uint64_t elapsed = (uint64_t)previous_us + (uint32_t)(now_us - state->last_us);
    state->last_us = now_us;
    elapsed = elapsed > packet_us ? elapsed - packet_us : 0;
    state->deficit_us = elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
    if (state->deficit_us <= reserve_us) {
        state->over_budget = false;
        return false;
    }
    // Retained source PCM can repay a short stall. Require the accepted-send
    // deficit to remain over budget for this entire opportunity to catch up.
    if (!state->over_budget) {
        state->over_budget = true;
        state->over_budget_since_us = now_us;
    }
    uint32_t over_us = now_us - state->over_budget_since_us;
    if (over_us < catchup_us) return false;
    // Only a sender already repaying lost time gets one packet interval
    // past the original deadline. Never move the deadline on each send.
    state->unrepaid = !catchup_us || state->deficit_us >= previous_us || over_us - catchup_us >= packet_us;
    return state->unrepaid;
}

static inline bool playback_continuity_sent(playback_continuity_t *state,
    uint32_t now_us, uint32_t packet_us, uint32_t reserve_us) {
    return playback_continuity_sent_guarded(state, now_us, packet_us, reserve_us, 0);
}
#endif
