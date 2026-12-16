// SPDX-License-Identifier: GPL-3.0-only
// Link TinyUSB's real Feature Unit callbacks to the AVRCP controller. A SET
// arrives in the USB timer and can be superseded before the main loop polls.
#define main standalone_volume_suite
#include "playback_volume_test.c"
#undef main

extern void uac_test_init(void);
extern void uac_test_set(int16_t db256);
extern int16_t uac_test_get(void);
extern void tud_suspend_cb(bool remote_wakeup);
extern void tud_resume_cb(void);

static void setup(uint8_t level) {
    uac_test_init();
    fixture(level,IGNORING_HOST,true);
    tinyusb_control_task();
    assert(uac_test_get()==bt_volume_to_usb(level));
}
static void poll(void) {
    tinyusb_control_task();
    bt_volume_poll();
}
static void tick(unsigned duration) {
    for (unsigned i=0;i<duration;i++) { tinyusb_control_task();advance(1); }
}

static void handoff_order(void) {
    enum { ACTIVE, STANDBY, EARLY_RETURN, NO_REPLY };
    for (unsigned route=ACTIVE;route<=NO_REPLY;route++) for(unsigned later=0;later<2;later++) {
        setup(63);
        if (route!=ACTIVE) {audio_owned=false;bluetooth_volume_ownership_lost();}
        query_delay=15;drop_interim=route==NO_REPLY;
        if (!later) uac_test_set(0);
        changed(23);
        if (later) uac_test_set(0);
        poll();poll();
        assert(bt_volume_native_readback_pending() && !usb_volume_relay.host_deferred);
        if (route==EARLY_RETURN) audio_owned=true;
        tick(550);
        if (!audio_owned) assert(physical==23 && !absolute_sets);
        audio_owned=true;tick(50);
        assert(absolute_sets==later && physical==(later?127:23));
        if (route!=NO_REPLY) assert(uac_test_get()==bt_volume_to_usb(physical));
    }
}

static void suspended_set(void) {
    enum { UNDRAINED, WAIT_GRANT, LEASE, BUSY };
    for (unsigned phase=UNDRAINED;phase<=BUSY;phase++) for (unsigned fast=0;fast<2;fast++) {
        setup(23);
        if (phase==WAIT_GRANT) hold_grant=true;
        if (phase==LEASE) (void)acquire_host_authority();
        if (phase==BUSY) bt_busy=true;
        uac_test_set(0);
        if (phase!=UNDRAINED) poll();
        tud_suspend_cb(false);
        if (!fast) tick(40);
        if (phase==WAIT_GRANT) grant_volume();
        bt_busy=hold_grant=false;
        assert(!absolute_sets && sink_volume.known && sink_volume.confirmed==23);
        tud_resume_cb();
        assert(uac_test_get()==bt_volume_to_usb(23));
        uac_test_set(uac_test_get());tick(100);
        assert(physical==23 && !absolute_sets);
    }
    // A native change during a lease still updates the next session's cache.
    setup(87);
    (void)acquire_host_authority();
    changed(23);
    assert(bt_volume_resume_gain()==UINT8_MAX);
    tick(10);
    assert(bt_volume_resume_gain()==23);
    tud_suspend_cb(false);tud_resume_cb();
    assert(uac_test_get()==bt_volume_to_usb(23) && !absolute_sets);
    bluetooth_volume_ownership_lost();
    assert(bt_volume_resume_gain()==UINT8_MAX);
}

static void stale_echo_on_handoff(void) {
    for (unsigned early=0;early<2;early++) {
        setup(63);
        audio_owned=false;bluetooth_volume_ownership_lost();
        uac_test_set(0);
        query_delay=15;changed(23);
        tick(early?5:30); // Read during the wait, or after the discarded SET.
        uac_test_set(uac_test_get());
        tick(30);
        audio_owned=true;tick(50);
        assert(!absolute_sets && physical==23 && uac_test_get()==bt_volume_to_usb(23));
    }
}

static void channel_order(void) {
    for (unsigned later=0;later<2;later++) for (unsigned fast=0;fast<2;fast++) {
        setup(23);
        if (!later) uac_test_set(0);
        bluetooth_volume_connection_changed(0);
        assert(bt_volume_resume_gain()==UINT8_MAX);
        if (later) uac_test_set(0);
        if (!fast) tick(1800);
        bluetooth_volume_connection_changed(7);
        event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,23,1);
        tick(20);
        assert(absolute_sets==later && physical==(later?127:23));
    }
    // Same channel ID, or peer selection first noticed while draining SET.
    for (unsigned changed_peer=0;changed_peer<2;changed_peer++) {
        setup(23);
        uac_test_set(0);
        if (changed_peer) peer[0]=2;
        else bluetooth_volume_connection_changed(7);
        poll();
        if (changed_peer) bluetooth_volume_connection_changed(7);
        event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,23,1);
        tick(20);
        assert(!absolute_sets && physical==23 && uac_test_get()==bt_volume_to_usb(23));
    }
}

static void expiry_from_usb_receipt(void) {
    for (unsigned expire=0;expire<2;expire++) {
        setup(23);
        now=UINT32_MAX-200;
        hold_grant=true;query_delay=450;
        changed(23);
        uint32_t received=now;
        uac_test_set(0);bt_busy=true;tick(4700);
        bt_busy=false;tick(200);
        assert(connection.wait_to_send && usb_volume_relay.host_since==received);
        now=received+BT_VOLUME_REQUEST_MS-(expire?0u:1u);
        grant_volume();tick(100);
        assert(physical==(expire?23:127) && absolute_sets==!expire);
    }
}

int main(void) {
    handoff_order();
    stale_echo_on_handoff();
    suspended_set();
    channel_order();
    expiry_from_usb_receipt();
    puts("Linked USB and AVRCP volume ordering, wake cache, channel turnover and request age passed");
    return 0;
}
