// SPDX-License-Identifier: GPL-3.0-only
// Link the adaptive controller to the real scheduler on both sides of a grant race.
#include <stdint.h>
#define PLAYBACK_TEST_PRESSURE
static void playback_bitrate_transport_stalled(void);
static void playback_bitrate_game_packet(uint32_t, uint32_t);
#define main pipeline_suite
#include "playback_pipeline_test.c"
#undef main

typedef struct { uint32_t epoch, flush_events; } bt_hci_radio_diagnostics_t;
static uint32_t bitrate_radio_epoch,bitrate_discontinuities;
static uint8_t bitrate_input;
static bool bitrate_game_requested;
static bool playback_pcm_warm(void) {
    assert(!pcm_locked);
    return playback_pcm.primed_on_wire;
}
static void bt_hci_radio_active(bool active) {(void)active;}
static bool bt_hci_radio_diagnostics(bt_hci_radio_diagnostics_t *out) {
    *out=(bt_hci_radio_diagnostics_t){.epoch=3};
    return true;
}
#include "playback_pressure.inc"

static void warm_sender(unsigned cost) {
    fixture(0);
    allow_recovery=aaceld_variable_allowed=true;
    assert(PLAYBACK_GAME_DEFAULT_MS==60 && PLAYBACK_USB_RESERVE==960);
    playback_game=(playback_game_t){.requested=true,.changed=true,.target=PLAYBACK_GAME_DEFAULT_MS,.low_sent=true,
        .low_latency_confirmed=true,.phase=GAME_CONFIRMED};
    receiver_buffer_ms=PLAYBACK_GAME_DEFAULT_MS;
    encode_cost=cost;
    bitrate_pressure=bitrate_discontinuities=bitrate_input=bitrate_radio_epoch=0;
    bitrate_game_requested=false;
    memset(&playback_work_metrics,0,sizeof(playback_work_metrics));
    playback_bitrate_reset(&playback_bitrate,255200,false);
    while (eld_packets<410u && now<5000) { playback_bitrate_poll(now); step(); }
    assert(!playback_bitrate.frozen && !playback_metrics.recoveries && !bitrate_pressure);
}

static void grant_race(unsigned cost,bool cancelled) {
    warm_sender(cost);
    unsigned start=media_last_sent_us/1000u;
    blocked_until=start+80-cost+cancelled;
    unsigned sent=eld_packets;
    while (media_tracker.streaming && now-start<130) {playback_bitrate_poll(now); step();}
    playback_bitrate_poll(now);
    unsigned wait_ms=70-cost;
    assert(playback_metrics.recoveries==1 && eld_packets==sent+!cancelled);
    assert(playback_work_metrics.cancelled_wait_us==(cancelled?1000u*wait_ms:0));
    assert(playback_trace.stats[TRACE_SEND_WAIT_US]==(cancelled?0:1000u*wait_ms));
    unsigned found=0;
    for (unsigned i=0;i<playback_trace.count;i++) {
        playback_trace_event_t e=playback_trace.events[i];
        if (e.kind!=TRACE_USB_CANCELLED_GRANT) continue;
        assert(e.a==wait_ms && e.b==60);
        ++found;
    }
    assert(found==cancelled && bitrate_pressure==1 && playback_bitrate.urgent);
    assert(playback_bitrate.target==220000);
    playback_audio_work(now);
    assert(bitrate_pressure==1);
}

static void deadline_controls(void) {
    enum { SHORT, EXACT, LATE_SOURCE, REOPEN, REPLACED, MIC, LOSS, SWITCH, RETRY };
    for (unsigned reason=SHORT; reason<=RETRY; ++reason) {
        warm_sender(4);
        blocked_until=now+100;
        while (!send_requested && now<blocked_until) step();
        assert(send_requested && media_tracker.codec_ready_to_send==1);
        media_tracker.send_wait_start=now-(reason==SHORT?7u:reason==EXACT?60u:66u);
        media_last_sent_us=time_us_32()-76000u;
        media_tracker.samples_ready=3360;
        if (reason==LATE_SOURCE) media_tracker.codec_ready_to_send=0;
        if (reason==REOPEN) ++usb_playback_revision;
        if (reason==REPLACED) ++control_session;
        if (reason==MIC) mic_usb_receiving=true;
        if (reason==LOSS) usb_recovery_drops=480;
        if (reason==SWITCH) playback_game.waiting_report=true;
        if (reason==RETRY) media_tracker.codec_ready_to_send=2;
        playback_audio_work(now);
        assert(playback_metrics.recoveries==1 && !playback_bitrate.urgent);
        assert(bitrate_pressure==(reason==EXACT));
    }
}

int main(void) {
    for(unsigned cost=4;cost<=7;cost+=3) {
        grant_race(cost,false);
        grant_race(cost,true);
    }
    deadline_controls();
    puts("ELD recovery counts a qualifying pending grant once, with the same target as an accepted grant");
    return 0;
}
