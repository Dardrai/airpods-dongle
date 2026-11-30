// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "../src/realtime_metrics.h"
#include "../src/tinyusb/dongle_protocol.h"

typedef struct { bool start_pending, releasing; } mic_decoder_lifecycle_t;
enum { OUTPUT, USB_PLAY, USB_MIC, PHONE, PHONE_START, CALL, MIC_REQUEST, MIC_ACTIVE, TRANSITION, CDC, BUSY_COUNT };
static bool busy[BUSY_COUNT];
static bool check_is_streaming(void) { return busy[OUTPUT]; }
static bool get_usb_streaming(void) { return busy[USB_PLAY]; }
static bool usb_mic_requested(void) { return busy[USB_MIC]; }
static bool phone_sink_active(void) { return busy[PHONE]; }
static bool phone_sink_start_pending(void) { return busy[PHONE_START]; }
static bool phone_call_active(void) { return busy[CALL]; }
static bool aacp_mic_requested(void) { return busy[MIC_REQUEST]; }
static bool aacp_mic_active(void) { return busy[MIC_ACTIVE]; }
static bool dongle_playback_transitioning(void) { return busy[TRANSITION]; }
static bool debug_cdc_terminal_connected(void) { return busy[CDC]; }
#include "main_idle_policy.inc"

// Exercise the real performance reply and count allocator traversals.
static unsigned heap_reads;
char __StackLimit[1];
static struct mallinfo { uint32_t uordblks, arena; } mallinfo(void) {
    return (struct mallinfo){.uordblks=0, .arena=++heap_reads};
}
static struct { bool streaming; } media_tracker;
static bool playback_pcm_initialized;
static unsigned playback_pcm_lock;
static struct { unsigned used, capacity; } playback_pcm;
static struct { unsigned pcm_peak, pcm_underflows, pcm_drops, encoded_units, encoder_last_us,
    encoder_max_us, send_failures, recoveries; } playback_metrics;
static unsigned playback_input(void) { return busy[USB_PLAY] ? DONGLE_INPUT_OWNERSHIP_USB : DONGLE_INPUT_OWNERSHIP_IDLE; }
static unsigned dongle_output_codec(void) { return DONGLE_OUTPUT_CODEC_AAC_ELD; }
static unsigned btstack_run_loop_get_time_ms(void) { return 123; }
static bool phone_sink_connected(void) { return false; }
static bool aacp_control_ready(void) { return true; }
static void critical_section_enter_blocking(unsigned *lock) { assert((*lock)++ == 0); }
static void critical_section_exit(unsigned *lock) { assert(--*lock == 0); }
#include "playback_performance.inc"

static void check_heap_report(bool active) {
    uint8_t report[DONGLE_PERFORMANCE_SIZE];
    unsigned before=heap_reads;
    playback_metrics.encoded_units=17;
    assert(dongle_playback_diagnostics(report,sizeof(report))==sizeof(report));
    assert(dongle_u32(report+DONGLE_PERFORMANCE_OFFSET_ENCODED_UNITS)==17);
    uint32_t heap=dongle_u32(report+DONGLE_PERFORMANCE_OFFSET_LINKED_HEAP_CAPACITY);
    assert(heap_reads==before+(active?0u:1u));
    assert(dongle_u32(report+DONGLE_PERFORMANCE_OFFSET_HEAP_ALLOCATED_BYTES)==(active?DONGLE_PERFORMANCE_UNAVAILABLE:0u));
    assert(dongle_u32(report+DONGLE_PERFORMANCE_OFFSET_HEAP_REMAINING_BYTES)==(active?DONGLE_PERFORMANCE_UNAVAILABLE:heap));
    assert(dongle_u32(report+DONGLE_PERFORMANCE_OFFSET_ALLOCATOR_ARENA_BYTES)==(active?DONGLE_PERFORMANCE_UNAVAILABLE:heap_reads));
}

int main(void) {
    mic_decoder_lifecycle_t decoder={0};
    assert(main_fully_idle(decoder));
    check_heap_report(false);
    for(unsigned i=0;i<BUSY_COUNT;++i) {
        busy[i]=true;
        assert(!main_fully_idle(decoder));
        check_heap_report(i != CDC);
        assert(realtime_loop_idle_us(0,100,main_fully_idle(decoder))==900);
        busy[i]=false;
    }
    check_heap_report(false);
    decoder.start_pending=true;assert(!main_fully_idle(decoder));
    decoder.start_pending=false;decoder.releasing=true;assert(!main_fully_idle(decoder));
    decoder.releasing=false;
    bool snapshot=main_fully_idle(decoder);
    busy[USB_PLAY]=true; // USB IRQ can start buffering just after the idle snapshot.
    assert(realtime_loop_idle_us(0,100,snapshot)==4900); // First preparation waits at most 5 ms.
    assert(!main_fully_idle(decoder));
    assert(realtime_loop_idle_us(5000,5100,main_fully_idle(decoder))==900);
    assert(realtime_loop_idle_us(5000,7000,main_fully_idle(decoder))==0);
    puts("main idle: every audio/transition/decoder/console owner keeps fast pacing; first wake bounded then fast");
}
