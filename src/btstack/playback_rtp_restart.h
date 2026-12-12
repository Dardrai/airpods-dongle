// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_DONGLE_PLAYBACK_RTP_RESTART_H
#define AIRPODS_DONGLE_PLAYBACK_RTP_RESTART_H

#include "classic/avdtp.h"

// BTstack thread only. The caller consumes one accepted USB ELD Suspend/Start
// pair on the same media channel, with no prepared AU or retry outstanding.
// Reset the AU and sample counters in the same callback only on success.
static inline bool playback_rtp_restart(uint16_t avdtp_cid, uint8_t local_seid, uint16_t media_cid) {
    if (!avdtp_cid || !local_seid || !media_cid) return false;
    avdtp_stream_endpoint_t *ep = avdtp_get_stream_endpoint_for_seid(local_seid);
    if (!ep || !ep->connection || ep->connection->avdtp_cid != avdtp_cid ||
        ep->connection->state != AVDTP_SIGNALING_CONNECTION_OPENED ||
        ep->l2cap_media_cid != media_cid || ep->state != AVDTP_STREAM_ENDPOINT_STREAMING ||
        ep->sep.type != AVDTP_SOURCE || ep->sep.media_type != AVDTP_AUDIO ||
        ep->sep.capabilities.media_codec.media_codec_type != AVDTP_CODEC_NON_A2DP ||
        ep->close_stream || ep->abort_stream || ep->suspend_stream ||
        ep->request_can_send_now || ep->rtp_sending) return false;
    ep->sequence_number = 1;
    return true;
}

#endif
