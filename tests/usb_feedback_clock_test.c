// SPDX-License-Identifier: GPL-3.0-only
#define main standard_pipeline_main
#include "playback_pipeline_test.c"
#undef main
#include "../src/tinyusb/dongle_protocol.h"
#include "playback_usb_queue.inc"

// Host rounds the advertised rate into whole stereo frames per USB millisecond.
static void closed_loop_host(int ppm, unsigned host_lead_ms) {
    playback_usb_clock_t clock = {0};
    playback_usb_clock_reset(&clock);
    int fill = PLAYBACK_USB_RESERVE;
    uint32_t fraction = 0;
    uint32_t scheduled[32];
    assert(host_lead_ms <= sizeof(scheduled) / sizeof(scheduled[0]));
    for (unsigned i = 0; i < host_lead_ms; ++i) scheduled[i] = 48u << 16;
    bool corrected = false;
    for (uint32_t ms = 1; ms <= 180000; ++ms) {
        uint32_t rate = playback_usb_feedback_read(&clock, ms * 1000);
        if (host_lead_ms) {
            // OUT packets already submitted to the host controller keep their original sizes.
            unsigned index = (ms - 1) % host_lead_ms;
            uint32_t due = scheduled[index];
            scheduled[index] = rate;
            rate = due;
        }
        fraction += (uint32_t)((int32_t)rate + (48 * (int64_t)ppm * 65536 / 1000000));
        fill += (int)(fraction >> 16);
        fraction &= 65535;
        if (ms % 10 == 0) {
            fill -= 480;
            assert(fill > 480 && fill < (int)PLAYBACK_USB_RESERVE + 480);
            playback_usb_clock_update(&clock, (uint32_t)fill, 480, false);
            playback_usb_feedback_publish(&clock, ms * 1000, true, 0);
            corrected |= rate != (48u << 16);
        }
    }
    assert(corrected);
}
int main(void) {
    uint8_t queue[12];
    assert(!dongle_playback_usb_queue(queue, 11));
#if AIRPODS_PIXEL_PACKET_PACING
    fixture(0);
    now = 100;
    usb_clock.fill_q8 = 960 * 256 + 128;
    playback_pcm.usb_pacing_reserve = 104;
    playback_usb_feedback_publish(&usb_clock, time_us_32(), true, 104);
    assert(dongle_playback_usb_queue(queue, 12) == 12 && queue[0] == 1 && queue[1] == 1);
    assert((queue[2] | (queue[3] << 8)) == 960 && dongle_u32(queue+4) == 960*256+128 && dongle_u32(queue+8) == 104);
    now += 50;
    assert(dongle_playback_usb_queue(queue, 12) == 12 && !queue[1]);
    playback_usb_feedback_publish(&usb_clock, time_us_32(), true, 0);
    playback_adjust.pending = true;
    assert(dongle_playback_usb_queue(queue, 12) == 12 && !queue[1]);
#else
    assert(!dongle_playback_usb_queue(queue, 12));
#endif
    for (int ppm = -500; ppm <= 500; ppm += 1000) {
        closed_loop_host(ppm, 0);
        closed_loop_host(ppm, 32);
    }
    const uint32_t nominal = 48u << 16;
    playback_usb_clock_reset(&usb_clock);
    usb_clock.fill_q8 = (PLAYBACK_USB_RESERVE - PLAYBACK_USB_FEEDBACK_BAND) * 256;
    playback_usb_feedback_publish(&usb_clock, 100000u, true, 0);
    assert(playback_usb_feedback_read(&usb_clock, 100000u) == nominal);
    usb_clock.fill_q8 -= 256;
    playback_usb_feedback_publish(&usb_clock, 101000u, true, 0);
    assert(playback_usb_feedback_read(&usb_clock, 101000u) == nominal + 3072u);
    usb_clock.fill_q8 = (PLAYBACK_USB_RESERVE + PLAYBACK_USB_FEEDBACK_BAND + 1u) * 256;
    playback_usb_feedback_publish(&usb_clock, 102000u, true, 0);
    assert(playback_usb_feedback_read(&usb_clock, 102000u) == nominal - 3072u);
    static playback_pcm_t reference;
    static playback_resample_t expected;
    playback_q31_t output[480 * 2];
    for (unsigned high = 0; high < 2; ++high) {
        fixture(0);
        usb_clock.fill_q8 = high ? 3000 * 256 : 0;
        usb_clock.rate_q16 = high ? 65600 : 65472;
        playback_pcm.fraction = 131072;
        reference = playback_pcm;
        assert(playback_pcm_prepare_resample(&reference, &expected, 480, 655360));
        playback_pcm_render_q31(&expected, output);
        media_tracker.samples_ready = 480;
        assert(audio_pcm_read(480) == 480);
        assert(!memcmp(output, encoder_pcm.q31, sizeof(output)));
        assert(playback_pcm.used == reference.used && playback_pcm.fraction == reference.fraction);
        uint32_t wanted = high ? nominal - 3072 : nominal + 3072;
        assert(playback_usb_feedback_read(&usb_clock, time_us_32()) == wanted);

        uint32_t stamp = UINT32_MAX - 10003u;
        playback_usb_feedback_publish(&usb_clock, stamp, true, 0);
        assert(playback_usb_feedback_read(&usb_clock, stamp + 49996u) == wanted);
        assert(playback_usb_feedback_read(&usb_clock, stamp + 50000u) == nominal);
        playback_usb_feedback_publish(&usb_clock, stamp, true, 0);
        playback_usb_clock_reset(&usb_clock);
        assert(playback_usb_feedback_read(&usb_clock, stamp + 32u) == nominal);
    }
    const uint32_t stamp = UINT32_MAX - 10003u;
    playback_usb_clock_reset(&usb_clock);
    playback_usb_feedback_publish(&usb_clock, stamp, true, PLAYBACK_USB_DEADBAND);
    assert(playback_usb_feedback_read(&usb_clock, stamp) == nominal);
    playback_usb_feedback_publish(&usb_clock, stamp, true, PLAYBACK_USB_DEADBAND + 1);
    assert(playback_usb_feedback_read(&usb_clock, stamp + 49996u) == nominal - (1u << 14));
    assert(playback_usb_feedback_read(&usb_clock, stamp + 50000u) == nominal);
    playback_usb_feedback_publish(&usb_clock, stamp, true, 480);
    playback_usb_feedback_publish(&usb_clock, stamp, false, 480);
    assert(playback_usb_feedback_read(&usb_clock, stamp) == nominal);
    puts("USB feedback: inverse clock correction, parked PCM, unity PCM, expiry, wrap and reset passed");
    return 0;
}
