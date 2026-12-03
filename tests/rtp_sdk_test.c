#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "classic/avdtp_source.h"
#include "l2cap.h"

// Real BTstack headers and functions, with a controllable endpoint/controller.
#undef log_error
#undef log_info
#undef log_debug
#define log_error(...) ((void)0)
#define log_info(...) ((void)0)
#define log_debug(...) ((void)0)

enum { seid = 1, media_cid = 0x40 };
static avdtp_stream_endpoint_t endpoint;
static avdtp_connection_t connection;
static l2cap_channel_t channel;
static bool present, channel_present, initial_credit, prepared_credit, fits, reserved;
static uint16_t l2cap_flushable_local_cid, remote_mtu;
static uint8_t acl[HCI_ACL_PAYLOAD_SIZE + 4], last[HCI_ACL_PAYLOAD_SIZE];
static uint16_t last_size;
static unsigned sends, releases;
static uint8_t hci_status;
static void (*on_handoff)(void);

avdtp_stream_endpoint_t *avdtp_get_stream_endpoint_for_seid(uint16_t id){
    return present && id == seid ? &endpoint : NULL;
}
uint16_t l2cap_get_remote_mtu_for_local_cid(uint16_t cid){
    assert(cid == media_cid);
    return remote_mtu;
}
uint16_t l2cap_max_mtu(void){ return sizeof(acl) - 8; }
bool l2cap_can_send_packet_now(uint16_t cid){ return cid == media_cid && initial_credit && !reserved; }
void l2cap_reserve_packet_buffer(void){ assert(!reserved); reserved = true; }
uint8_t *l2cap_get_outgoing_buffer(void){ assert(reserved); return acl + 8; }
bool hci_is_packet_buffer_reserved(void){ return reserved; }
void hci_release_packet_buffer(void){ assert(reserved); reserved = false; releases++; }
uint8_t *hci_get_outgoing_packet_buffer(void){ assert(reserved); return acl; }
static l2cap_channel_t *l2cap_get_channel_for_local_cid(uint16_t cid){
    return cid == media_cid && channel_present ? &channel : NULL;
}
bool hci_can_send_prepared_acl_packet_now(hci_con_handle_t handle){
    assert(handle == channel.con_handle);
    return prepared_credit;
}
static bool l2cap_payload_fits_acl_buffer(uint16_t len, uint16_t trailer){
    return fits && len + trailer <= l2cap_max_mtu();
}
static uint8_t l2cap_classic_packet_boundary_flag(void){ return 0; }

uint8_t hci_send_acl_packet_buffer(int size){
    assert(reserved && size >= 8 && (size_t)size <= sizeof(acl));
    uint8_t status = hci_status;
    if (status == ERROR_CODE_SUCCESS){
        sends++;
        last_size = (uint16_t)(size - 8);
        memcpy(last, acl + 8, last_size);
    }
    hci_release_packet_buffer();
    if (on_handoff) on_handoff();
    return status;
}

#include "rtp_sdk.inc"

void rtp_sdk_test_open(uint16_t next_sequence){
    avdtp_reset_stream_endpoint(&endpoint);
    endpoint.sequence_number = next_sequence;
    endpoint.l2cap_media_cid = media_cid;
    endpoint.connection = &connection;
    connection.avdtp_cid = 1;
    channel.local_cid = media_cid;
    channel.remote_cid = 0x60;
    channel.con_handle = 7;
    remote_mtu = l2cap_max_mtu();
    present = channel_present = initial_credit = prepared_credit = fits = true;
    reserved = false;
    hci_status = ERROR_CODE_SUCCESS;
    on_handoff = NULL;
    sends = releases = last_size = 0;
}

const uint8_t *rtp_sdk_test_last_packet(uint16_t *size){
    *size = last_size;
    return last;
}

void rtp_sdk_test_can_send(bool available){
    initial_credit = available;
}

static const uint8_t payload[] = {0x80, 0x12, 0x34, 0x56};
static uint8_t send_skip(uint16_t skip){
    return avdtp_source_stream_send_media_payload_rtp_with_skip(
        1, seid, 1, 0x01020304, payload, sizeof(payload), skip);
}
static uint16_t packet_sequence(void){ return (uint16_t)((last[2] << 8) | last[3]); }

static void try_reentrant_send(void){
    // HCI already freed its buffer; the same endpoint is still committing this packet.
    assert(!reserved && send_skip(0) == BTSTACK_ACL_BUFFERS_FULL);
    l2cap_reserve_packet_buffer();  // A different protocol now owns it.
}
static void reopen_and_send(void){
    on_handoff = NULL;
    avdtp_reset_stream_endpoint(&endpoint);
    endpoint.connection = &connection;
    endpoint.l2cap_media_cid = media_cid;   // Same identifiers, new stream.
    hci_status = ERROR_CODE_SUCCESS;
    assert(send_skip(0) == ERROR_CODE_SUCCESS && packet_sequence() == 0);
}

int main(void){
    rtp_sdk_test_open(42);
    present = false;
    assert(send_skip(9) == ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER);
    present = true;
    endpoint.l2cap_media_cid = 0;
    assert(send_skip(9) == ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER);
    endpoint.l2cap_media_cid = media_cid;
    connection.avdtp_cid++;
    assert(send_skip(9) == ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER);
    connection.avdtp_cid--;
    remote_mtu = 15;
    assert(send_skip(9) == ERROR_CODE_MEMORY_CAPACITY_EXCEEDED);
    remote_mtu = UINT16_MAX;
    assert(avdtp_source_stream_send_media_payload_rtp(1, seid, 0, 0, payload, UINT16_MAX)
           == ERROR_CODE_MEMORY_CAPACITY_EXCEEDED);
    initial_credit = false;
    assert(send_skip(9) == BTSTACK_ACL_BUFFERS_FULL);
    assert(endpoint.sequence_number == 42 && sends == 0 && releases == 0 && !reserved);

    initial_credit = true;
    channel_present = false;
    assert(send_skip(9) == L2CAP_LOCAL_CID_DOES_NOT_EXIST && !reserved && releases == 1);
    channel_present = true;
    prepared_credit = false;
    assert(send_skip(9) == BTSTACK_ACL_BUFFERS_FULL && !reserved && releases == 2);
    prepared_credit = true;
    fits = false;
    assert(send_skip(9) == ERROR_CODE_INVALID_HCI_COMMAND_PARAMETERS && !reserved && releases == 3);
    fits = true;
    hci_status = BTSTACK_ACL_BUFFERS_FULL;
    on_handoff = try_reentrant_send;
    assert(send_skip(9) == BTSTACK_ACL_BUFFERS_FULL && reserved && releases == 4);
    assert(endpoint.sequence_number == 42 && !endpoint.rtp_sending && sends == 0);
    uint8_t refused_packet[12 + sizeof(payload)];
    memcpy(refused_packet, acl + 8, sizeof(refused_packet));
    hci_release_packet_buffer();

    hci_status = ERROR_CODE_SUCCESS;
    assert(send_skip(9) == ERROR_CODE_SUCCESS && reserved && sends == 1);
    assert(packet_sequence() == 51 && endpoint.sequence_number == 52);
    assert(last_size == 12 + sizeof(payload) && last[0] == 0x80 && last[1] == 0xe0);
    assert(memcmp(last, refused_packet, last_size) == 0);
    assert(memcmp(last + 4, "\x01\x02\x03\x04\x11\x22\x33\x44", 8) == 0);
    assert(memcmp(last + 12, payload, sizeof(payload)) == 0);
    hci_release_packet_buffer();
    on_handoff = NULL;
    assert(avdtp_source_stream_send_media_payload_rtp(1, seid, 0, 1, payload, sizeof(payload)) == 0);
    assert(packet_sequence() == 52 && last[1] == 0x60);
    rtp_sdk_test_open(UINT16_MAX - 2);
    assert(send_skip(3) == 0 && packet_sequence() == 0 && endpoint.sequence_number == 1);

    // Reentrant close/reopen reuses the same physical endpoint memory and IDs.
    for (unsigned fail = 0; fail < 2; fail++){
        rtp_sdk_test_open(42);
        hci_status = fail ? ERROR_CODE_HARDWARE_FAILURE : ERROR_CODE_SUCCESS;
        on_handoff = reopen_and_send;
        assert(send_skip(9) == (fail ? ERROR_CODE_HARDWARE_FAILURE : ERROR_CODE_SUCCESS));
        assert(endpoint.sequence_number == 1 && !reserved);
    }
    // Existing callers retain the original prepared-send refusal contract.
    prepared_credit = false;
    l2cap_reserve_packet_buffer();
    assert(l2cap_send_prepared(media_cid, 1) == BTSTACK_ACL_BUFFERS_FULL && reserved);
    hci_release_packet_buffer();
    assert(l2cap_send_prepared_owned(media_cid, 1) == BTSTACK_ACL_BUFFERS_FULL && !reserved);
    puts("Pinned RTP header, retries, buffer ownership and endpoint lifecycle passed");
    return 0;
}
