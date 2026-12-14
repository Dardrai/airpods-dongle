// SPDX-License-Identifier: GPL-3.0-only
#ifndef AACP_MIC_TIMING_H
#define AACP_MIC_TIMING_H

#include <stdatomic.h>
#include "aacp_mic_dec.h"
#include "btstack_aacp.h"

// The USB reader can interrupt the control thread. All other fields belong to
// the BTstack loop. Only the valid SDU walk observes clocks; never log AUs.
static _Atomic uint32_t mic_usb_underfill;

typedef struct {
    uint32_t control_session, mic_session, elapsed_ms;
    uint32_t packets, units, malformed, irregular_batches, role_changes, packet_pairs;
    uint32_t arrival_last_ms, arrival_max_ms, header_last_ms, header_max_ms;
    uint32_t header_repeats, header_backwards, max_spacing_difference_ms;
    uint32_t within_uneven, across_uneven, repeated_units, backward_units;
    uint32_t within_max_ticks, across_max_ticks;
    uint32_t submit_rejected, decoded, published, usb_zero_frames;
    uint32_t first_uneven_packet, first_uneven_slot, first_uneven_ticks;
    uint32_t first_uneven_arrival_ms, first_uneven_header_ms;
    uint32_t first_reject_packet, first_reject_elapsed_ms;
    uint32_t first_reject_arrival_ms, first_reject_header_ms;
    uint32_t start_ms, last_header, last_arrival, last_position;
    uint8_t owner, primary;
    bool running, have_arrival, have_position;
} mic_timing_t;

static mic_timing_t mic_timing;
static uint32_t mic_sequence;

static void mic_timing_start(uint32_t now, aacp_mic_owner_t owner, uint8_t primary) {
    if (++mic_sequence == 0) ++mic_sequence;
    mic_timing = (mic_timing_t) {
        .control_session = aacp_control_session(), .mic_session = mic_sequence,
        .running = true, .owner = owner, .primary = primary, .start_ms = now,
        .decoded = aacp_mic_dec_valid_frames(), .published = aacp_mic_dec_completed(),
        .usb_zero_frames = atomic_load_explicit(&mic_usb_underfill, memory_order_relaxed)
    };
}

// Store baselines while running, then freeze the deltas on close. A read
// during capture uses a copy, so no client consumes another client's counts.
static void mic_timing_freeze(mic_timing_t *t, uint32_t now) {
    if (!t->running) return;
    t->elapsed_ms = now - t->start_ms;
    t->decoded = aacp_mic_dec_valid_frames() - t->decoded;
    t->published = aacp_mic_dec_completed() - t->published;
    t->usb_zero_frames = t->owner == AACP_MIC_USB ?
        atomic_load_explicit(&mic_usb_underfill, memory_order_relaxed) - t->usb_zero_frames : 0;
    t->running = false;
}

static void mic_timing_malformed(void) {
    if (!mic_timing.running) return;
    ++mic_timing.malformed;
    mic_timing.have_position = mic_timing.have_arrival = false;
}

static void mic_timing_primary(uint8_t primary) {
    if (!mic_timing.running) return;
    // Both swap notifications break the clock chain, even if audio arrives
    // between them. Count only the resulting change of identified source.
    mic_timing.have_position = mic_timing.have_arrival = false;
    if (!primary) return;
    if (mic_timing.primary != primary && (mic_timing.primary || mic_timing.packets))
        ++mic_timing.role_changes;
    mic_timing.primary = primary;
}

static void mic_timing_packet(uint32_t now, uint32_t header) {
    mic_timing_t *t = &mic_timing;
    ++t->packets;
    t->arrival_last_ms = t->header_last_ms = 0;
    if (t->have_arrival) {
        ++t->packet_pairs;
        uint32_t host = now - t->last_arrival;
        uint32_t remote = header - t->last_header;
        t->arrival_last_ms = host;
        t->header_last_ms = remote;
        if (host > t->arrival_max_ms) t->arrival_max_ms = host;
        if (remote >= 0x80000000u) ++t->header_backwards;
        else {
            if (!remote) ++t->header_repeats;
            if (remote > t->header_max_ms) t->header_max_ms = remote;
            uint32_t diff = host >= remote ? host - remote : remote - host;
            if (diff > t->max_spacing_difference_ms) t->max_spacing_difference_ms = diff;
        }
    }
    t->last_header = header;
    t->last_arrival = now;
    t->have_arrival = true;
}

static void mic_timing_unit(uint32_t position, unsigned slot, bool accepted) {
    mic_timing_t *t = &mic_timing;
    ++t->units;
    if (!accepted && ++t->submit_rejected == 1) {
        t->first_reject_packet = t->packets;
        t->first_reject_elapsed_ms = t->last_arrival - t->start_ms;
        t->first_reject_arrival_ms = t->arrival_last_ms;
        t->first_reject_header_ms = t->header_last_ms;
    }
    if (t->have_position) {
        // The reviewed 9B47 writer advances 180 ticks per unit. It can
        // rebase between packets. A different step is not proof of loss.
        uint32_t step = position - t->last_position;
        uint32_t *maximum = slot ? &t->within_max_ticks : &t->across_max_ticks;
        if (step >= 0x80000000u) ++t->backward_units;
        else if (!step) ++t->repeated_units;
        else if (step > *maximum) *maximum = step;
        if (step != 180u) {
            if (slot) ++t->within_uneven;
            else ++t->across_uneven;
            if (!t->first_uneven_packet) {
                t->first_uneven_packet = t->packets;
                t->first_uneven_slot = slot;
                t->first_uneven_ticks = step;
                t->first_uneven_arrival_ms = t->arrival_last_ms;
                t->first_uneven_header_ms = t->header_last_ms;
            }
        }
    }
    t->have_position = true;
    t->last_position = position;
}

#endif
