// SPDX-License-Identifier: GPL-3.0-only
// Run the pinned SDK initiator and acceptor on the same endpoint. The idle
// fixture supplies the firmware reactions, including explicit Start approval.
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "classic/avdtp.h"
#include "classic/avdtp_util.h"
#include "classic/avdtp_acceptor.h"
#include "classic/avdtp_initiator.h"
#include "btstack_debug.h"
#include "l2cap.h"

static avdtp_stream_endpoint_t ep;
static avdtp_connection_t cn;
static unsigned grants, peer_events, local_commands;
static uint8_t signal_id;

uint8_t l2cap_send(uint16_t cid, const uint8_t *data, uint16_t length) {
    assert(cid == 12 && data[1] == signal_id);
    if ((data[0] & 3) == AVDTP_CMD_MSG) {
        assert(length == 3);
        ++local_commands;
    } else assert(length == 2 && (data[0] & 3) == AVDTP_RESPONSE_ACCEPT_MSG);
    return 0;
}
uint8_t avdtp_request_can_send_now_acceptor(avdtp_connection_t *c) {
    assert(c == &cn);
    ++grants;
    return 0;
}
void avdtp_signaling_emit_accept(uint16_t cid, uint8_t seid, avdtp_signal_identifier_t si, bool local) {
    assert(cid == 10 && seid == 5 && !local);
    if (si == AVDTP_SI_ACCEPT_START) {
        assert(ep.acceptor_config_state == AVDTP_ACCEPTOR_W4_USER_CONFIRM_START_STREAM);
        ep.acceptor_config_state = AVDTP_ACCEPTOR_W2_ACCEPT_START_STREAM;
        ++grants;
    } else {
        assert(si == signal_id);
        ++peer_events;
    }
}

// Any local accept, reject or unrelated signaling callback fails the test.
#undef log_error
#undef log_debug
#undef log_info
#define log_error(...) ((void)0)
#define log_debug(...) ((void)0)
#define log_info(...) ((void)0)
#define avdtp_get_stream_endpoint_for_seid(id) ((id)==5 ? &ep : NULL)
#define avdtp_get_stream_endpoints() NULL
#define avdtp_get_next_transaction_label() 1
#define avdtp_local_seid(p) ((p)->sep.seid)
#define avdtp_signaling_emit_accept_for_stream_endpoint(...) abort()
#define avdtp_signaling_emit_general_reject(...) abort()
#define avdtp_signaling_emit_reject(...) abort()
#define avdtp_emit_sink_and_source(...) abort()
#define avdtp_prepare_capabilities(...) abort()
#define avdtp_request_can_send_now_initiator(...) abort()
#define avdtp_signaling_create_fragment(...) (abort(),0)
#define avdtp_signaling_emit_capabilities_of_service_category(...) abort()
#define avdtp_signaling_emit_configuration(...) abort()
#define avdtp_signaling_emit_delay(...) abort()
#define avdtp_signaling_emit_sep(...) abort()
#define avdtp_signaling_emit_sep_done(...) abort()
#define avdtp_streaming_emit_can_send_media_packet_now(...) abort()
static int unexpected_configuration(void) {abort();}
#define avdtp_unpack_service_capabilities(...) unexpected_configuration()
#define avdtp_validate_media_configuration(...) (abort(),0)
#define btstack_linked_list_iterator_init(...) abort()
#define btstack_linked_list_iterator_has_next(...) (abort(),false)
#define btstack_linked_list_iterator_next(...) (abort(),NULL)
#define get_bit16(...) (abort(),false)
#define is_avdtp_remote_seid_registered(...) (abort(),false)
#define l2cap_create_channel(...) abort()
#define l2cap_disconnect(...) abort()
#define l2cap_send_prepared(...) abort()
#undef BTSTACK_FILE__
#include "classic/avdtp_acceptor.c"
#undef BTSTACK_FILE__
#include "classic/avdtp_initiator.c"

void avdtp_crossed_peer(bool start, bool sent) {
    ep = (avdtp_stream_endpoint_t){.sep.seid=5, .remote_sep.seid=8, .l2cap_media_cid=0x40, .connection=&cn,
        .acceptor_config_state=AVDTP_ACCEPTOR_STREAM_CONFIG_IDLE,
        .initiator_config_state=AVDTP_INITIATOR_STREAM_CONFIG_IDLE,
        .state=start ? AVDTP_STREAM_ENDPOINT_OPENED : AVDTP_STREAM_ENDPOINT_STREAMING,
        .suspend_stream=!start, .start_stream=start};
    signal_id = start ? AVDTP_SI_START : AVDTP_SI_SUSPEND;
    cn = (avdtp_connection_t){.avdtp_cid=10, .initiator_local_seid=5, .initiator_remote_seid=8,
        .l2cap_signaling_cid=12, .state=AVDTP_SIGNALING_CONNECTION_OPENED,
        .initiator_connection_state=AVDTP_SIGNALING_CONNECTION_INITIATOR_IDLE,
        .acceptor_connection_state=AVDTP_SIGNALING_CONNECTION_ACCEPTOR_IDLE,
        .acceptor_signaling_packet={.transaction_label=2, .signal_identifier=signal_id,
            .message_type=AVDTP_CMD_MSG, .packet_type=AVDTP_SINGLE_PACKET}};
    grants = peer_events = local_commands = 0;
    if (sent) avdtp_initiator_stream_config_subsm_handle_can_send_now_signaling(&cn);
    assert(local_commands == sent);
    uint8_t command[] = {0x20,signal_id,5 << 2};
    avdtp_acceptor_stream_config_subsm(&cn,command,sizeof(command),2);
    while (grants) {
        --grants;
        avdtp_acceptor_stream_config_subsm_run(&cn);
    }
    assert(peer_events == 1 && ep.state == (start ? AVDTP_STREAM_ENDPOINT_STREAMING : AVDTP_STREAM_ENDPOINT_OPENED));
    assert(sent ? ep.initiator_config_state == AVDTP_INITIATOR_W4_ANSWER : (ep.start_stream || ep.suspend_stream));
}

void avdtp_crossed_complete(void) {
    if (local_commands) {
        cn.initiator_signaling_packet = (avdtp_signaling_packet_t){.transaction_label=1, .signal_identifier=signal_id,
            .message_type=AVDTP_RESPONSE_ACCEPT_MSG, .packet_type=AVDTP_SINGLE_PACKET};
        uint8_t ack[] = {0x12,signal_id};
        avdtp_initiator_stream_config_subsm(&cn,ack,sizeof(ack),2);
    } else {
        avdtp_initiator_stream_config_subsm_handle_can_send_now_signaling(&cn);
        assert(!local_commands);
    }
    assert(ep.initiator_config_state == AVDTP_INITIATOR_STREAM_CONFIG_IDLE && !ep.start_stream && !ep.suspend_stream);
}
