// SPDX-License-Identifier: GPL-3.0-only
#include "media_control.h"
#include "dongle_control.h"
#include "dongle_rpc.h"
#include "uac.h"
#include "../btstack/btstack_aacp.h"
#include "../btstack/btstack_avdtp_source.h"

#include <stdatomic.h>
#include <stddef.h>
#include "tusb.h"
#include "pico/time.h"
#if AIRPODS_HEAD_TRACKING
#include "dongle_protocol_spec.h"
#include "motion_usb.h"
#endif

#define MEDIA_QUEUE_LENGTH 8u

typedef struct {
    uint32_t generation;
    uint32_t intent_epoch, deadline;
    uint32_t ownership, mic_generation;
    uint16_t usage;
    bool automatic;
} media_event_t;

static media_event_t queue[MEDIA_QUEUE_LENGTH];
static _Atomic uint32_t written;
static _Atomic uint32_t read;
static _Atomic uint32_t host_state;
static _Atomic uint32_t pause_epoch;
static _Atomic uint32_t automatic_epoch;
static _Atomic uint32_t pause_sent;
static _Atomic uint32_t play_sent;
static bool release_pending;
static uint16_t last_usage;
// One HID IN transfer at a time; these fields belong to the USB task/callbacks.
// RP2350 queues completions before reset/setup; tud_task drains them before
// usb_media_task can submit a report in the next configuration.
static bool receipt_pending;
static media_event_t receipt;

bool usb_media_enqueue(enum usb_media_command command) {
    uint16_t usage;
    switch (command) {
        case USB_MEDIA_PLAY: case USB_MEDIA_PAUSE: usage = 0x00cd; break;
        // shortcut: Android may map Pause to BREAK; universal auto-pause needs host support, never a toggle fallback.
        case USB_MEDIA_PAUSE_ONLY: usage = 0x00b1; break;
        case USB_MEDIA_AUTO_PAUSE: usage = 0x00b1; break;
        case USB_MEDIA_AUTO_PLAY: usage = 0x00b0; break;
        case USB_MEDIA_NEXT: usage = 0x00b5; break;
        case USB_MEDIA_PREVIOUS: usage = 0x00b6; break;
        case USB_MEDIA_STOP: usage = 0x00b7; break;
        default: return false;
    }
    uint32_t state = atomic_load_explicit(&host_state, memory_order_acquire);
    if (!(state & 1u)) return false;
    uint32_t w = atomic_load_explicit(&written, memory_order_relaxed);
    uint32_t r = atomic_load_explicit(&read, memory_order_acquire);
    if (w - r >= MEDIA_QUEUE_LENGTH) return false;
    bool automatic=command==USB_MEDIA_AUTO_PAUSE || command==USB_MEDIA_AUTO_PLAY;
    queue[w % MEDIA_QUEUE_LENGTH] = (media_event_t){
        .generation=state, .usage=usage, .automatic=automatic,
        .ownership=aacp_audio_ownership_epoch(), .mic_generation=usb_mic_request_generation(),
        .intent_epoch=atomic_load_explicit(automatic ? &automatic_epoch : &pause_epoch,
                                         memory_order_acquire),
        .deadline=time_us_32()+5000000u};
    atomic_store_explicit(&written, w + 1u, memory_order_release);
    return atomic_load_explicit(&host_state, memory_order_acquire) == state;
}

uint32_t usb_media_generation(void) {
    return atomic_load_explicit(&host_state, memory_order_acquire);
}

uint32_t usb_media_pause_sent(void) {
    return atomic_load_explicit(&pause_sent, memory_order_acquire);
}

uint32_t usb_media_play_sent(void) {
    return atomic_load_explicit(&play_sent, memory_order_acquire);
}

void usb_media_cancel_pause(void) {
    atomic_fetch_add_explicit(&pause_epoch, 1u, memory_order_acq_rel);
}

void usb_media_cancel_automatic(void) {
    atomic_fetch_add_explicit(&automatic_epoch, 1u, memory_order_acq_rel);
}

void usb_media_set_available(bool available) {
#if AIRPODS_HEAD_TRACKING
    usb_motion_reset();
#endif
    dongle_control_available(available);
    dongle_rpc_available(available);
    uint32_t old = atomic_load_explicit(&host_state, memory_order_relaxed);
    uint32_t next = ((old + 2u) & ~1u) | (uint32_t)available;
    atomic_store_explicit(&host_state, next, memory_order_release);
    receipt_pending = false;
    atomic_store_explicit(&read, atomic_load_explicit(&written, memory_order_acquire),
                          memory_order_release);
    last_usage = 0;
    // A suspended bus cannot transmit; release first when the host returns.
    release_pending = true;
}

static bool send_usage(const media_event_t *event) {
    uint16_t usage = event->usage;
    const uint8_t report[] = {(uint8_t)usage, (uint8_t)(usage >> 8)};
    receipt_pending = event->automatic;
    if (receipt_pending) receipt = *event;
    if (!tud_hid_report(1, report, sizeof(report))) {
        receipt_pending = false;
        return false;
    }
    last_usage = usage;
    return true;
}

void tud_hid_report_complete_cb(uint8_t instance, uint8_t const *report, uint16_t length) {
    // TinyUSB includes the report ID in its completed endpoint buffer.
#if AIRPODS_HEAD_TRACKING
    if (instance == 0 && report && length == USB_MOTION_SIZE + 1 && report[0] == USB_MOTION_INPUT_ID) {
        usb_motion_completed();
        return;
    }
#endif
    if (instance != 0 || report == NULL || length != 3 || report[0] != 1 ||
        !receipt_pending || (uint16_t)(report[1] | (uint16_t)report[2] << 8) != receipt.usage) return;
    receipt_pending = false;
    if (receipt.ownership != aacp_audio_ownership_epoch() ||
        receipt.mic_generation != usb_mic_request_generation()) return;
    if (receipt.generation == usb_media_generation() &&
        receipt.intent_epoch == atomic_load_explicit(&automatic_epoch,
                                                      memory_order_acquire))
        atomic_fetch_add_explicit(receipt.usage == 0x00b0 ? &play_sent : &pause_sent,
                                  1u, memory_order_release);
}

void tud_hid_report_failed_cb(uint8_t instance, hid_report_type_t type,
                              uint8_t const *report, uint16_t length) {
    (void)length;
    if (instance == 0 && type == HID_REPORT_TYPE_INPUT && (!report || report[0] == 1)) {
        receipt_pending = false;
        // A failed release can leave the host holding the previous key.
        release_pending = true;
    }
}

void usb_media_task(void) {
    uint32_t state = atomic_load_explicit(&host_state, memory_order_acquire);
    if (!(state & 1u)) return;
    if (release_pending) {
        if (tud_hid_ready() && send_usage(&(media_event_t){0})) release_pending = false;
        return;
    }
    // Stale events can be published by a Bluetooth callback interrupted by reset.
    for (unsigned i = 0; i < MEDIA_QUEUE_LENGTH; ++i) {
        uint32_t r = atomic_load_explicit(&read, memory_order_relaxed);
        uint32_t w = atomic_load_explicit(&written, memory_order_acquire);
        if (r == w) break;
        media_event_t event = queue[r % MEDIA_QUEUE_LENGTH];
        bool takeover_pause = event.usage==0x00b1 && !event.automatic;
        // A quick handback can leave the same owner visible on both USB ticks.
        // Only a takeover Pause is meant for the departing playback session.
        bool stale_owner = !takeover_pause &&
            (!aacp_audio_owned() || event.ownership != aacp_audio_ownership_epoch());
        bool stale_wear = event.automatic && (event.mic_generation != usb_mic_request_generation() ||
                                              usb_mic_requested() ||
                                              (event.usage == 0x00b1 && !get_usb_streaming()));
        if (event.generation != state || stale_owner || stale_wear || ((event.automatic || takeover_pause) &&
            (event.intent_epoch != atomic_load_explicit(event.automatic ? &automatic_epoch : &pause_epoch,
                                                       memory_order_acquire) ||
             (int32_t)(time_us_32()-event.deadline)>=0))) {
            atomic_store_explicit(&read, r + 1u, memory_order_release);
            continue;
        }
        if (tud_hid_ready() && send_usage(&event)) {
            release_pending = true;
            atomic_store_explicit(&read, r + 1u, memory_order_release);
        }
        return;
    }
#if AIRPODS_HEAD_TRACKING
    usb_motion_task();
#endif
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t requested) {
#if AIRPODS_HEAD_TRACKING
    if (instance == 0 && report_id == USB_MOTION_RATE_ID &&
        report_type == HID_REPORT_TYPE_FEATURE && buffer && requested && usb_audio_available()) {
        buffer[0] = usb_motion_rate();
        return 1;
    }
#endif
    if (instance == 0 && report_id == 2 && report_type == HID_REPORT_TYPE_FEATURE)
        return dongle_control_get(buffer, requested);
    if (instance == 0 && report_id == 3 && report_type == HID_REPORT_TYPE_FEATURE)
        return dongle_rpc_get(buffer, requested);
    if (instance != 0 || report_id != 1 || report_type != HID_REPORT_TYPE_INPUT ||
        buffer == NULL || requested < 2) return 0;
    buffer[0] = (uint8_t)last_usage;
    buffer[1] = (uint8_t)(last_usage >> 8);
    return 2;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type, uint8_t const *buffer,
                           uint16_t size) {
#if AIRPODS_HEAD_TRACKING
    // Windows may pad this feature to the vendor collection's largest report.
    if (instance == 0 && report_id == USB_MOTION_RATE_ID && report_type == HID_REPORT_TYPE_FEATURE &&
        buffer && (size == 1 || size == DONGLE_USB_REPORT_COUNT) && usb_audio_available())
        usb_motion_set_rate(buffer[0]);
#endif
    if (instance == 0 && report_id == 2 && report_type == HID_REPORT_TYPE_FEATURE)
        dongle_control_set(buffer, size);
    if (instance == 0 && report_id == 3 && report_type == HID_REPORT_TYPE_FEATURE)
        dongle_rpc_set(buffer, size);
}
