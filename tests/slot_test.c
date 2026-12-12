// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include "../src/diagnostic_report.h"
#include "../src/slot_storage.c"

uint8_t legacy_flash[PICO_FLASH_SIZE_BYTES];
typedef struct {
    uint8_t value[32];
    unsigned length, stores;
} test_record_t;
static test_record_t slots, policy, game;
static bool available, fail_store, corrupt_store, lose_store;
static const uint8_t first[6] = {0x10, 2, 3, 4, 5, 6};
static const uint8_t second[6] = {0x20, 8, 9, 10, 11, 12};

static test_record_t *record_for(void *context, uint32_t tag) {
    assert(context == &slots);
    if (tag == SLOT_TAG) return &slots;
    if (tag == RECONNECT_TAG) return &policy;
    assert(tag == GAME_BUFFER_TAG);
    return &game;
}
static int get(void *context, uint32_t tag, uint8_t *buffer, uint32_t size) {
    test_record_t *record = record_for(context, tag);
    if (buffer == NULL) return (int)record->length;
    if (size > record->length) size = record->length;
    memcpy(buffer, record->value, size);
    return (int)size;
}
static int store(void *context, uint32_t tag, const uint8_t *data, uint32_t size) {
    test_record_t *record = record_for(context, tag);
    assert(size == (tag == SLOT_TAG ? 14 : 2));
    ++record->stores;
    if (fail_store) return 2;
    memcpy(record->value, data, size);
    record->length = lose_store ? 0 : size;
    if (corrupt_store) record->value[tag==SLOT_TAG?2:1] ^= 1;
    return 0;
}
static const btstack_tlv_t impl = {get, store, NULL};
void btstack_tlv_get_instance(const btstack_tlv_t **tlv, void **context) {
    *tlv = available ? &impl : NULL;
    *context = &slots;
}
static void reset(void) {
    memset(legacy_flash, 0xff, sizeof(legacy_flash));
    slots = policy = game = (test_record_t){0};
    available = true;
    fail_store = corrupt_store = lose_store = false;
}
static void expect_mac(bool left, const uint8_t expected[6]) {
    uint8_t mac[6];
    if (left) read_slot1_mac(mac);
    else read_slot2_mac(mac);
    assert(memcmp(mac, expected, 6) == 0);
}
typedef struct { uint32_t terminal_generation; } bootsel_request_t;
static jmp_buf entered_bootrom;
static unsigned usb_ticks, radio_stops, storage_messages, report_replies;
static void cyw43_arch_deinit(void) { ++radio_stops; }
static void tinyusb_task(void) { assert(radio_stops == 1); ++usb_ticks; }
static uint32_t debug_cdc_terminal_generation(void) { return usb_ticks >= 10 ? 7 : 6; }
static bool debug_cdc_terminal_connected(void) { return usb_ticks >= 10; }
static bool debug_cdc_output_pending(void) { return usb_ticks < 15; }
static bool debug_cdc_report_ready(void) { return usb_ticks == 20; }
static int report_write(const char *format, ...) {
    va_list args;
    char row[128];
    va_start(args, format);
    vsnprintf(row, sizeof(row), format, args);
    va_end(args);
    assert(strstr(row, "USB recovery"));
    ++report_replies;
    return 0;
}
static void debug_cdc_report_poll(bool (*emit)(char, unsigned, diagnostic_write_t)) {
    assert(emit('t', 0, report_write));
}
static uint32_t get_absolute_time(void) { return usb_ticks; }
static uint32_t to_ms_since_boot(uint32_t time) { return time; }
static void sleep_ms(unsigned ms) { assert(ms == 1 && usb_ticks < 30); }
static bool bootsel_request_poll(bootsel_request_t *state, uint32_t now) {
    state->terminal_generation = debug_cdc_terminal_generation();
    return now == 25;
}
static void bootsel_enter_if_current(uint32_t generation) {
    assert(generation == 7 && usb_ticks == 25);
    longjmp(entered_bootrom, 1);
}
static int storage_status(const char *line) {
    assert(strstr(line, "USB recovery") && !debug_cdc_output_pending());
    ++storage_messages;
    return 0;
}
#define puts storage_status
#include "main_pairing_storage.inc"
#undef puts
static void test_storage_recovery(void) {
    reset();
    require_pairing_storage(); // Healthy empty store starts normally.
    assert(!usb_ticks && !radio_stops && !slots.stores);
    for (unsigned bad = 0; bad < 2; ++bad) {
        reset();
        slots.length = 14; slots.value[0] = bad ? 1 : 2; slots.value[1] = bad ? 3 : 1;
        memcpy(slots.value+2, first, 6); memcpy(slots.value+8, second, 6);
        uint8_t before[sizeof(slots.value)];
        memcpy(before, slots.value, sizeof(slots.value));
        usb_ticks = radio_stops = storage_messages = report_replies = 0;
        if (!setjmp(entered_bootrom)) {
            require_pairing_storage();
            assert(false); // Invalid records must never fall through to radio startup.
        }
        assert(radio_stops == 1 && storage_messages == 1 && report_replies == 1 && !slots.stores);
        assert(!memcmp(before, slots.value, sizeof(slots.value)));
    }
}
static void test_game_buffer_storage(void) {
    uint8_t milliseconds = 0;
    bool automatic;
    reset();
    assert(!read_game_buffer_ms(NULL));
    assert(read_game_buffer_ms(&milliseconds) && milliseconds == 60);
    assert(write_game_buffer_ms(60) && !game.stores);
    assert(write_slot1_mac(first) && write_slot2_mac(second) && write_uint8_last_flash(2));
    assert(write_reconnect_policy(true));
    const uint8_t targets[] = {15, 30, 60};
    for (unsigned i = 0; i < sizeof(targets); ++i) {
        assert(write_game_buffer_ms(targets[i]));
        assert(game.length == 2 && game.value[0] == 1 && game.value[1] == targets[i]);
        assert(read_game_buffer_ms(&milliseconds) && milliseconds == targets[i]);
        assert(write_game_buffer_ms(targets[i]) && game.stores == i + 1);
    }
    for (unsigned ms = 0; ms <= UINT8_MAX; ++ms) {
        if (ms != 15 && ms != 30 && ms != 60) assert(!write_game_buffer_ms((uint8_t)ms));
    }
    assert(game.stores == 3 && read_game_buffer_ms(&milliseconds) && milliseconds == 60);
    assert(slots.stores == 3 && read_uint8_last_flash() == 2);
    expect_mac(true, first);
    expect_mac(false, second);
    assert(policy.stores == 1 && read_reconnect_policy(&automatic) && automatic);

    fail_store = true;
    assert(!write_game_buffer_ms(30));
    assert(read_game_buffer_ms(&milliseconds) && milliseconds == 60);
    fail_store = false;
    assert(write_game_buffer_ms(15));
    lose_store = true;
    assert(!write_game_buffer_ms(60)); // A missing tag must not verify as the default.
    lose_store = false;
    corrupt_store = true;
    assert(!write_game_buffer_ms(30));

    for (unsigned bad = 0; bad < 4; ++bad) {
        reset();
        game.length = bad == 0 ? 1 : bad == 1 ? 3 : 2;
        game.value[0] = bad == 2 ? 2 : 1;
        game.value[1] = bad == 3 ? 45 : 30;
        assert(!read_game_buffer_ms(&milliseconds) && milliseconds == 60);
        assert(!write_game_buffer_ms(60) && !write_game_buffer_ms(15) && !game.stores);
        assert(write_reconnect_policy(true) && write_slot1_mac(first));
        assert(!game.stores);
    }
    reset();
    available = false;
    assert(!read_game_buffer_ms(&milliseconds) && milliseconds == 60);
    assert(!write_game_buffer_ms(60) && !write_game_buffer_ms(30) && !game.stores);
}
int main(void) {
    test_storage_recovery();
    test_game_buffer_storage();
    const uint8_t empty[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    reset();
    assert(read_uint8_last_flash() == 1 && slots.stores == 0);
    expect_mac(true, empty);
    reset();
    bool automatic=true;
    assert(read_reconnect_policy(&automatic) && !automatic && !policy.stores);
    assert(write_reconnect_policy(false) && !policy.stores);
    assert(write_slot1_mac(first) && write_slot2_mac(second) && write_uint8_last_flash(2));
    unsigned previous_stores=slots.stores;
    assert(write_reconnect_policy(true) && policy.stores==1);
    assert(write_reconnect_policy(true) && policy.stores==1);
    assert(read_reconnect_policy(&automatic) && automatic);
    assert(write_reconnect_policy(false) && policy.stores==2);
    assert(read_uint8_last_flash()==2 && slots.stores==previous_stores);
    expect_mac(true,first);expect_mac(false,second);
    fail_store=true;assert(!write_reconnect_policy(true));
    assert(read_reconnect_policy(&automatic) && !automatic);
    fail_store=false;corrupt_store=true;assert(!write_reconnect_policy(true));
    for(unsigned bad=0;bad<4;++bad) {
        reset();policy.length=bad==0?1:bad==1?3:2;
        policy.value[0]=bad==2?2:1;policy.value[1]=bad==3?2:0;
        assert(!read_reconnect_policy(&automatic) && !automatic);
        assert(!write_reconnect_policy(true) && !policy.stores);
    }
    reset();available=false;
    assert(!read_reconnect_policy(&automatic) && !automatic && !write_reconnect_policy(true));
    assert(!read_reconnect_policy(NULL));
    reset();
    assert(write_slot1_mac(first) && slots.stores == 1);
    assert(write_slot1_mac(first) && slots.stores == 1);
    assert(write_uint8_last_flash(2) && slots.stores == 2);
    assert(write_uint8_last_flash(2) && slots.stores == 2);
    assert(write_slot2_mac(second) && slots.stores == 3);
    assert(read_uint8_last_flash() == 2);
    expect_mac(true, first);
    expect_mac(false, second);
    assert(!write_uint8_last_flash(0) && !write_uint8_last_flash(3));
    assert(!write_slot1_mac(NULL) && slots.stores == 3);
    fail_store = true;
    assert(!write_uint8_last_flash(1));
    assert(read_uint8_last_flash() == 2);
    expect_mac(true, first);
    fail_store = false;
    corrupt_store = true;
    assert(!write_uint8_last_flash(1));

    reset();
    memcpy(legacy_flash + LEGACY_PAGE, first, 6);
    memcpy(legacy_flash + LEGACY_PAGE + 6, second, 6);
    legacy_flash[LEGACY_PAGE + FLASH_PAGE_SIZE - 1] = 2;
    uint8_t before[PICO_FLASH_SIZE_BYTES];
    memcpy(before, legacy_flash, sizeof(before));
    assert(read_uint8_last_flash() == 2 && slots.stores == 0);
    expect_mac(true, first);
    expect_mac(false, second);
    assert(write_uint8_last_flash(2) && slots.stores == 1); // Migrate even if this field is unchanged.
    assert(memcmp(before, legacy_flash, sizeof(before)) == 0);
    memset(legacy_flash, 0, sizeof(legacy_flash));
    expect_mac(true, first); // New records take precedence over the untouched legacy sector.
    expect_mac(false, second);

    for (unsigned bad_length = 13; bad_length <= 15; ++bad_length) {
        reset();
        slots.length = bad_length;
        slots.value[0] = 9; // Unknown version or wrong length must not be silently overwritten.
        slots.value[1] = 1;
        assert(read_uint8_last_flash() == 0xff);
        expect_mac(true, empty);
        assert(!write_slot1_mac(first) && slots.stores == 0);
    }
    reset();
    slots.length = 14;
    slots.value[0] = 1;
    slots.value[1] = 3;
    assert(!write_uint8_last_flash(1) && slots.stores == 0);
    available = false;
    assert(read_uint8_last_flash() == 0xff && !write_slot1_mac(first));
    expect_mac(true, empty);
    puts("slot TLV: migration, reconnect and Game Mode preferences, peer preservation and failed/unknown storage passed");
}
