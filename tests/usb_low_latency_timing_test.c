// SPDX-License-Identifier: GPL-3.0-only
// Compare 30 and 60 ms receiver targets at the same PCM cadence and USB feedback.
// The receiver FIFO below is a timing oracle, not a model of AirPods concealment.
#define main standard_pipeline_main
#include "playback_pipeline_test.c"
#undef main

static bool accepted_packet(playback_continuity_t *state, uint32_t stamp_us) {
    uint32_t budget_us = PLAYBACK_GAME_DEFICIT_MS * 1000u;
    return playback_continuity_sent_guarded(state, stamp_us, 10000u, budget_us, budget_us);
}

static void catchup_grace_survives_the_microsecond_wrap(void) {
    const uint32_t starts[] = {0u, UINT32_MAX - 79999u, UINT32_MAX - 49999u, UINT32_MAX - 144999u};
    for (unsigned i = 0; i < sizeof(starts) / sizeof(starts[0]); ++i) {
        playback_continuity_t continuity = {0};
        uint32_t start = starts[i];
        assert(!accepted_packet(&continuity, start));
        assert(!accepted_packet(&continuity, start + 50000u));
        assert(!accepted_packet(&continuity, start + 60000u));
        assert(!accepted_packet(&continuity, start + 70000u));
        assert(!accepted_packet(&continuity, start + 75000u));
        // Repaying exactly to the budget cancels the old grace at its deadline.
        assert(!accepted_packet(&continuity, start + 80000u));
        assert(continuity.deficit_us == 30000u && !continuity.over_budget);
        assert(!accepted_packet(&continuity, start + 115000u));
        assert(!accepted_packet(&continuity, start + 125000u));
        assert(!accepted_packet(&continuity, start + 135000u));
        playback_continuity_t stalled = continuity;
        assert(accepted_packet(&stalled, start + 145000u));
        // A shrinking deficit gets at most one more packet interval, measured
        // from the original deadline, even when the timer wraps.
        assert(!accepted_packet(&continuity, start + 140000u));
        assert(!accepted_packet(&continuity, start + 145000u));
        assert(!accepted_packet(&continuity, start + 150000u));
        assert(accepted_packet(&continuity, start + 155000u));
    }
}

static void low_latency_fixture(unsigned target_ms) {
    fixture(0);
#if AIRPODS_USB_ELD_RTP_RESTART
    retained_usb.media_cid = 0; // No suspended media channel precedes this steady stream.
#endif
    playback_idle_phase = PLAYBACK_RUNNING;
    playback_game = (playback_game_t){
        .requested = target_ms != 150u,
        .changed = target_ms != 150u,
        .target = target_ms,
        .low_sent = playback_game_low_target(target_ms),
        .low_latency_confirmed = playback_game_low_target(target_ms),
        .phase = target_ms == 150u ? GAME_OFF : GAME_CONFIRMED,
    };
    receiver_buffer_ms = (uint16_t)target_ms;
    while (eld_packets < 20u) step();
    // Measure a steady stream from the requested reserve. The inherited fixture
    // deliberately starts its ordinary controls with a 60 ms receiver instead.
    sink_started = true;
    sink_frames = target_ms * 48u;
    sink_underruns = 0;
}

static void grant_every(unsigned spacing_ms, unsigned duration_ms) {
    unsigned started = now;
    blocked_until = media_last_sent_us / 1000u + spacing_ms;
    while (now - started < duration_ms && media_tracker.streaming) {
        unsigned packets = eld_packets;
        step();
        if (eld_packets != packets)
            blocked_until = media_last_sent_us / 1000u + spacing_ms;
    }
}

static void short_jitter_is_repaid_by_real_pcm(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    unsigned started = now, sent_before = emitted;
    grant_every(12u, 36u);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending);
    assert(media_tracker.streaming && !playback_transport_stale && !sink_underruns);
    assert(media_tracker.samples_ready <= playback_pcm.used);
    assert(playback_pcm.used > PLAYBACK_USB_RESERVE);

    // Existing queued source data really can catch up when grants become free.
    // It must not be discarded or represented by invented RTP sequence gaps.
    blocked_until = 0;
    unsigned resumed = now;
    while (now - resumed < 500u) step();
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && !sink_underruns);
    assert(abs((int)((now - started) * 48u) - (int)(emitted - sent_before)) <= 480);
    assert(!rtp_skipped_numbers && eld_units == eld_packets && media_tracker.rtp_timestamp == emitted);
}

static void a_repayable_gap_gets_one_catchup_window(unsigned target_ms) {
    low_latency_fixture(target_ms);
    unsigned started = now, sent_before = emitted, packets_before = eld_packets;
    // Both senders exceed the same deficit threshold. Only the 60 ms model
    // has enough buffered audio to cover this gap before the next packet.
    blocked_until = media_last_sent_us / 1000u + 45u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(eld_packets == packets_before + 1u);
    assert(playback_trace.stats[TRACE_SEND_GAP_US] == 45000u);
    assert(output_continuity.over_budget && output_continuity.deficit_us == 35000u);
    assert((sink_underruns != 0) == (target_ms < 45u));
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    blocked_until = 0;
    unsigned resumed = now;
    while (now - resumed < 500u) step();
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    assert(abs((int)((now - started) * 48u) - (int)(emitted - sent_before)) <= 480);
    assert(!rtp_skipped_numbers && eld_units == eld_packets && media_tracker.rtp_timestamp == emitted);
}

static void a_shrinking_deficit_can_finish_repayment(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    encode_cost = 8u;
    allow_recovery = true;
    const unsigned start = media_last_sent_us / 1000u, first = eld_packets;
    blocked_until = start + 50u;
    while (now - start < 500u && media_tracker.streaming) {
        unsigned before = eld_packets;
        step();
        assert(!playback_metrics.recoveries && !suspend_recovery_pending);
        assert(playback_pcm.used >= PLAYBACK_USB_RESERVE);
        if (eld_packets != before && eld_packets - first <= 6u) {
            // At 82 ms the sender is still 32 ms late. The next AU gets
            // back to budget without throwing away the queued source.
            unsigned index = eld_packets - first - 1u;
            assert(media_last_sent_us / 1000u - start == 50u + index * 8u);
            assert(output_continuity.deficit_us == 40000u - index * 2000u);
            assert(output_continuity.over_budget == (index < 5u));
        }
    }
    assert(eld_packets >= first + 6u && media_tracker.streaming && !output_continuity.over_budget);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!rtp_skipped_numbers && eld_units == eld_packets && media_tracker.rtp_timestamp == emitted);
}

static void larger_receiver_keeps_the_same_real_source_time(void) {
    const unsigned targets[] = {60u, 150u};
    for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        low_latency_fixture(targets[i]);
        unsigned started = now, sent_before = emitted;
        grant_every(12u, 216u);
        int deficit = (int)((now - started) * 48u) - (int)(emitted - sent_before);
        assert(deficit > 30 * 48 && deficit < 60 * 48);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !sink_underruns);
        assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
        assert(media_tracker.samples_ready <= playback_pcm.used);
        blocked_until = 0;
        unsigned resumed = now;
        while (now - resumed < 500u) step();
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !sink_underruns);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers);
    }
}

static void relay_keeps_one_unit_until_normal_buffer_returns(void) {
    fixture(0);
    is_usb_streaming=false;
    phone_active=phone_opened=phone_buffer_started=true;
    assert(playback_pcm_reset(&playback_pcm,8192,false));
    playback_pcm.primed_on_wire=true;
    generated=encoded=encode_cost=0;
    phone_ingress(4320);
    playback_game=(playback_game_t){.changed=true,.target=PLAYBACK_GAME_DEFAULT_MS,.low_sent=true};
    for (unsigned i=0;i<4;++i) {
        if (i==1) {
            playback_game.target=150;
            playback_game.waiting_report=true;
        }
        if (i==2) playback_game=(playback_game_t){.target=150};
        now+=10;
        avdtp_audio_timeout_handler(&media_tracker.audio_timer);
        playback_audio_work(now);
        // The relay can aggregate two units only after normal buffering resumes.
        assert(send_requested==(i!=2));
        if (send_requested) {
            assert(media_tracker.codec_num_frames==(i==3 ? 2 : 1));
            send_requested=false;
            a2dp_demo_send_media_packet();
        }
    }
    assert(eld_packets==3 && eld_units==4 && media_tracker.rtp_timestamp==4*480);
}

static void nominal_grants_do_not_repay_an_established_deficit(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    unsigned started = now, sent_before = emitted, packets_before = eld_packets;
    allow_recovery = true;
    blocked_until = media_last_sent_us / 1000u + 45u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(eld_packets == packets_before + 1u);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending);

    // The transport becomes perfectly regular again, but it does not deliver
    // the real queued source any faster than playback. The lost phase persists.
    grant_every(10u, 100u);
    assert(playback_trace.stats[TRACE_SEND_GAP_US] == 45000u);
    assert((int)((now - started) * 48u) - (int)(emitted - sent_before) > 30 * 48);
    assert(playback_metrics.recoveries == 1u);
    assert(suspend_recovery_pending && recovery_reset_encoder && !media_tracker.streaming);
    assert(playback_trace.usb_stale_recoveries == 1u);
    assert(!rtp_skipped_numbers && media_tracker.rtp_timestamp == emitted);
}

static void pending_receipts_track_debt_without_acting_early(void) {
    for (unsigned waiting = 0; waiting < 2u; ++waiting) {
        low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
        playback_game.waiting_tx = waiting == 0u;
        playback_game.waiting_report = waiting != 0u;
        grant_every(12u, 216u);
        assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(output_continuity.armed && output_continuity.deficit_us > 30000u);
        assert(!rtp_skipped_numbers);
    }
}

static void confirmation_preserves_only_unrepaid_time(void) {
    const unsigned when[] = {0, 17, 35, 43, 55, 85};
    const unsigned gaps[] = {10, 20, 30, 40, 41, 45};
    for (unsigned g=0; g<sizeof(gaps)/sizeof(gaps[0]); ++g)
    for (unsigned spacing=0; spacing<=10; spacing+=10)
    for (unsigned i=0; i<sizeof(when)/sizeof(when[0]); ++i) {
        unsigned gap=gaps[g];
        low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
        allow_recovery=true;
        unsigned start=media_last_sent_us/1000u;
        blocked_until=start+gap;
        if (when[i]) {
            playback_game.low_latency_confirmed=false;
            playback_game.waiting_report=true;
            playback_game.phase=GAME_SENT;
        }
        while (now-start<650 && media_tracker.streaming) {
            if (playback_game.waiting_report && now-start>=when[i]) {
                assert(!playback_metrics.recoveries && !playback_transport_stale);
                playback_adjust_request(&playback_adjust,1500,PLAYBACK_GAME_DEFAULT_MS);
                assert(!playback_game_step(&playback_game,true,true,true,now,true,PLAYBACK_GAME_DEFAULT_MS));
                assert(playback_game.low_latency_confirmed && !playback_adjust_busy(&playback_adjust));
                assert(!playback_adjust.failed && !playback_adjust.goal_frames);
            }
            unsigned before=eld_packets;
            step();
            if (eld_packets!=before) blocked_until=spacing ? media_last_sent_us/1000u+spacing : 0;
        }
        bool unrepaid=spacing && gap>40;
        assert(playback_metrics.recoveries==(unsigned)unrepaid && suspend_recovery_pending==unrepaid);
        // A confirmed recovery trims the remaining backlog to the startup reserve.
        // No PCM loss may have caused the decision itself.
        assert(!playback_metrics.pcm_underflows && (unrepaid || !playback_metrics.pcm_drops));
        assert(playback_trace.usb_stale_recoveries==(unsigned)unrepaid);
        assert(!playback_trace.usb_drop_recoveries);
        assert(!rtp_skipped_numbers && eld_units==eld_packets && media_tracker.rtp_timestamp==emitted);
    }
}

static void zero_only_restore_requires_independent_loss(void) {
    for (unsigned path=0; path<7; ++path) {
        low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
        allow_recovery=true;
        playback_game.low_latency_confirmed=false;
        playback_game.target=150;
        playback_game.waiting_report=true;
        playback_game.phase=GAME_RESTORING;
        playback_game.restore_check=(playback_restore_check_t){
            .cid=1, .retried=true, .encoder_epoch=encoder_job.epoch_at_prepare, .session=encoder_job.session
        };
        if (path!=1) grant_every(12,240);
        assert(!playback_metrics.recoveries && media_tracker.streaming);
        playback_game.restore_zero_reports=path==2 ? 1 : 2;
        playback_game.zero_restart_used=path==3;
        if (path==4) ++playback_game.restore_check.encoder_epoch;
        if (path==5) ++playback_game.restore_check.session;
        playback_game.sent_since=now-(path==6 ? 2200u : 2000u);
        assert(!playback_game_step(&playback_game,true,true,true,now,false,PLAYBACK_GAME_DEFAULT_MS));
        assert(playback_game.restore_failed);
        grant_every(10,100);
        assert(playback_metrics.recoveries==(path==0) && suspend_recovery_pending==(path==0));
        assert(playback_game.zero_restart_used==(path==0 || path==3));
        assert(!rtp_skipped_numbers);
        if (path==1) {
            // A later unrelated delay cannot spend that evidence.
            grant_every(12,240);
            assert(!playback_metrics.recoveries && !playback_game.restore_zero_reports);
        }
    }
}

static void primer_grant_cannot_borrow_future_music(void) {
    // The timer keeps accruing work during delayed grants, but until
    // the tenth primer is accepted only the newest 30 ms of USB sound remains.
    for (unsigned cost=5;cost<=9;++cost)
    for (unsigned after=1;after<=9;after+=2)
    for (unsigned hold=10;hold<=40;hold+=5) {
        fixture(0);
        playback_idle_phase=PLAYBACK_RUNNING;
        waveform_fixture=waveform_float=true;
        waveform_frames=0;
        waveform_hz[0]=401;waveform_hz[1]=997;
        waveform_antiphase=false;
        playback_pcm_clear(&playback_pcm,audio_slot_capacity());
        usb_ingress_frames=generated=0;
        for (unsigned i=0;i<30;++i) ingress(48);
        playback_pcm.primed_on_wire=false;
        playback_pcm.priming=PLAYBACK_PRIMING_FRAMES;
        playback_game=(playback_game_t){.requested=true,.target=150,.changed=true,.waiting_report=true};
        encode_cost=cost;
        while (eld_packets<after && now<150) step();
        assert(eld_packets==after && !playback_pcm.primed_on_wire);
        blocked_until=now+hold;
        while (!playback_pcm.primed_on_wire && now<200) step();
        assert(playback_pcm.primed_on_wire && eld_packets==10);
        while (now<400) step();
        assert(eld_packets>=35 && !playback_metrics.pcm_underflows && !playback_trace.stats[TRACE_ACTIVE_DROP]);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers && eld_units==eld_packets);
        assert(media_tracker.rtp_timestamp==eld_packets*480 && PLAYBACK_USB_RESERVE==960);
    }
    waveform_fixture=false;
}

static void depleted_return_rebuilds_normal_buffer(void) {
    const unsigned reports_ms[]={0,1,13,21,28,39};
    for (unsigned i=0;i<sizeof(reports_ms)/sizeof(reports_ms[0]);++i) {
        waveform_start(401,997,false,true);
        unsigned start=now, packets=eld_packets;
        // The measured delay determines sender work. It does not tell us
        // exactly how much audio the physical buds have left to play.
        playback_game.target=150;
        playback_game.requested=true;
        if (reports_ms[i]) playback_adjust_request(&playback_adjust,reports_ms[i]*10,150);
        else playback_adjust=(playback_adjust_t){.pending=true,.target=150,.interval=9,.goal_frames=7200};
        do step(); while (playback_adjust_busy(&playback_adjust) && now-start<2500);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        int gained=(int)((eld_packets-packets)*10)-(int)(now-start);
        assert(abs(gained-(int)(150-reports_ms[i]))<=10);
        unsigned settled=now;
        while (now-settled<500) step();
        assert(media_tracker.streaming && !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers && eld_units==eld_packets);
        assert(media_tracker.rtp_timestamp==eld_packets*480 && PLAYBACK_USB_RESERVE==960);
        waveform_fixture=false;
    }
}

static uint32_t zero_during_encode(uint32_t rate) {
    if (encode_in_progress) host_scheduled_rate = NULL;
    return rate;
}

static void full_refill_respects_the_next_audio_deadline(void) {
    for (unsigned cost = 5; cost <= 8; ++cost)
    for (unsigned in_flight = 0; in_flight < 2; ++in_flight) {
        waveform_start(401, 997, false, true);
        encode_cost = cost;
        playback_game.target = 150;
        playback_game.waiting_report = true;
        playback_game.phase = GAME_RESTORING;
        // Poll the reply either while waiting for the next timer or after
        // encoding the old AU, before its send grant. A full refill starts
        // with no receiver margin for a premature clock switch.
        if (in_flight) {
            host_scheduled_rate = zero_during_encode;
            while (host_scheduled_rate && now < 650) step();
            assert(!host_scheduled_rate && playback_encoder_busy());
        } else {
            unsigned before = eld_packets;
            while (eld_packets == before && now < 650) step();
            assert(eld_packets == before + 1 && !playback_encoder_busy() && !send_requested);
        }
        assert(now < media_tracker.audio_timer.timeout);
        unsigned start = now, packets = eld_packets;
        playback_adjust = (playback_adjust_t){.pending=true, .target=150, .interval=9, .goal_frames=7200};
        do step(); while (playback_adjust_busy(&playback_adjust) && now - start < 2000);
        assert(!playback_adjust_busy(&playback_adjust) && !playback_game.failed);
        int gained = (int)((eld_packets - packets) * 10) - (int)(now - start);
        assert(abs(gained - 150) <= 10);
        assert(media_tracker.streaming && !playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        assert(!playback_metrics.recoveries && !rtp_skipped_numbers && eld_units == eld_packets);
        assert(media_tracker.rtp_timestamp == eld_packets * 480);
        waveform_fixture = false;
    }
}

static void finite_clock_adjustment_owns_its_phase(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    // A real below-target delay receipt asks the finite controller to fill the
    // receiver at nine-millisecond cadence. Its existing bounds own this phase.
    playback_adjust_request(&playback_adjust, 50u, PLAYBACK_GAME_DEFAULT_MS);
    assert(playback_adjust.pending && playback_adjust.interval == 9u);
    grant_every(12u, 180u);
    assert(playback_adjust.running && playback_adjust.target == PLAYBACK_GAME_DEFAULT_MS);
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
    assert(!output_continuity.armed && !output_continuity.deficit_us);
    playback_adjust_cancel_stream(&media_tracker, now, playback_adjust_interval(&playback_adjust));
    blocked_until = 0;
    unsigned resumed = now;
    while (now - resumed < 500u) step();
    assert(!playback_metrics.recoveries && !suspend_recovery_pending && media_tracker.streaming);
    assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows && !rtp_skipped_numbers);
}

static void invalidated_work_cannot_carry_the_old_phase_deficit(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    unsigned started = now, packets_before = eld_packets;
    blocked_until = media_last_sent_us / 1000u + 45u;
    while (eld_packets == packets_before && now - started < 60u) step();
    assert(output_continuity.deficit_us > 30000u && !playback_metrics.recoveries);
    assert(playback_encoder_busy());
    unsigned timestamp = media_tracker.rtp_timestamp, sequence = aaceld_frame_sequence;
    ++usb_playback_revision;
    dongle_playback_encode_complete();
    assert(!playback_encoder_busy() && encoder_job.cancelled == 1u);
    assert(!output_continuity.armed && !output_continuity.deficit_us);
    assert(!playback_transport_stale && !playback_metrics.recoveries);
    assert(media_tracker.rtp_timestamp == timestamp && aaceld_frame_sequence == sequence);
    assert(!media_tracker.codec_storage_count && !rtp_skipped_numbers);
}

static void cumulative_usb_deficit_uses_the_same_sender_guard(void) {
    low_latency_fixture(PLAYBACK_GAME_DEFAULT_MS);
    unsigned started = now, sent_before = emitted;
    allow_recovery = true;
    blocked_until = media_last_sent_us / 1000u + 12u;
    while (now - started < 240u && media_tracker.streaming) {
        // Every source frame is still retained before any recovery decision.
        // The trigger must be accumulated lateness, not fabricated PCM loss.
        assert(!playback_metrics.pcm_drops && !playback_metrics.pcm_underflows);
        unsigned packets = eld_packets;
        step();
        if (eld_packets != packets)
            blocked_until = media_last_sent_us / 1000u + 12u;
    }
    // Twelve-millisecond grants never violate either receiver budget, but
    // each 10 ms AU loses another 2 ms. A nominal-rate sender cannot refill that
    // lost reserve later unless it actually sends retained PCM faster than real
    // time. Waiting for the 60 ms USB source queue to overflow misses this case.
    assert(playback_trace.stats[TRACE_SEND_GAP_US] <= 12000u);
    assert((int)((now - started) * 48u) - (int)(emitted - sent_before) > 30 * 48);
    assert(playback_metrics.recoveries == 1u);
    assert(suspend_recovery_pending && recovery_reset_encoder && !media_tracker.streaming);
    assert(playback_trace.usb_stale_recoveries == 1u);
    assert(!rtp_skipped_numbers && media_tracker.rtp_timestamp == emitted);
}

int main(void) {
    _Static_assert(PLAYBACK_GAME_STEADY_PACING && PLAYBACK_GAME_DEFICIT_MS == 30u &&
                   PLAYBACK_GAME_TRANSPORT_BUDGET_MS == 60u, "Keep sender recovery fixed across targets");
    usb_normal_consecutive_send_gaps(-50);
    usb_normal_consecutive_send_gaps(-500);
    catchup_grace_survives_the_microsecond_wrap();
    short_jitter_is_repaid_by_real_pcm();
    a_repayable_gap_gets_one_catchup_window(30);
    a_repayable_gap_gets_one_catchup_window(60);
    a_shrinking_deficit_can_finish_repayment();
    larger_receiver_keeps_the_same_real_source_time();
    relay_keeps_one_unit_until_normal_buffer_returns();
    pending_receipts_track_debt_without_acting_early();
    confirmation_preserves_only_unrepaid_time();
    zero_only_restore_requires_independent_loss();
    primer_grant_cannot_borrow_future_music();
    depleted_return_rebuilds_normal_buffer();
    game_off_preserves_one_burst();
    full_refill_respects_the_next_audio_deadline();
    finite_clock_adjustment_owns_its_phase();
    invalidated_work_cannot_carry_the_old_phase_deficit();
    nominal_grants_do_not_repay_an_established_deficit();
    cumulative_usb_deficit_uses_the_same_sender_guard();
    printf("%u ms USB timing: repaid jitter, receiver-budget controls and bounded cumulative-deficit recovery passed\n",
           PLAYBACK_GAME_DEFAULT_MS);
    return 0;
}
