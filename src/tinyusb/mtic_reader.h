// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "dongle_protocol.h"

// State for one direct earbud. The updater owns the underlying RX allocation
// exclusively. Desktop clients never supply a UARP packet or an asset ID.
typedef struct {
    uint32_t size, offset;
    uint16_t requested, count;
    uint8_t status[DONGLE_MTIC_STATUS_SIZE];
    uint8_t chunk[DONGLE_MTIC_STATUS_MAX_CHUNK];
    uint8_t header[44];
    enum { MTIC_SYNC, MTIC_PROTOCOL, MTIC_MODEL, MTIC_VERSION, MTIC_OFFER,
           MTIC_READING, MTIC_FINISHING, MTIC_DONE } phase;
    bool awaiting, delivered;
} mtic_reader_t;

static uint16_t mtic_word(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }
static uint32_t mtic_number(const uint8_t *p) { return ((uint32_t)mtic_word(p) << 16) | mtic_word(p+2); }
static void mtic_put(uint8_t *p, uint16_t n) { p[0] = n >> 8; p[1] = (uint8_t)n; }

// Parse only a fully framed, live-session, direct UARP response. A peer can
// announce its asset immediately after Sync, before the version reply. Only
// retain the offer here. Never acknowledge it before the root's protocol,
// model and installed version have all been confirmed.
static uint8_t mtic_receive(mtic_reader_t *r, uint16_t type, const uint8_t *p, uint16_t n, bool staged) {
    static const uint8_t model[] = {0xbc,9,0x63,0,0x21,0,0,0,0,0,0,0,1,0,0,0,5};
    uint8_t *offer = r->status + DONGLE_MTIC_STATUS_OFFSET_ANNOUNCEMENT;
    if (type == 5 && r->phase >= MTIC_PROTOCOL && n == 30 && !memcmp(p, "MTIC", 4)) {
        uint16_t id = mtic_word(p+6), parts = mtic_word(p+28);
        uint32_t size = mtic_number(p+24);
        if (mtic_word(p+4) != 10 || !id || id == UINT16_MAX || !parts || parts > DONGLE_MTIC_STATUS_MAX_PARTS ||
            size < 44u + 40u*parts || size > DONGLE_MTIC_STATUS_MAX_BYTES) return DONGLE_RPC_ERROR_UNSUPPORTED;
        if (r->size && memcmp(offer, p, 30)) return DONGLE_RPC_ERROR_STALE;
        memcpy(offer, p, 30);
        r->size = size;
        return 0;
    }
    if ((type == 0 && r->phase != MTIC_SYNC) || type == 8 ||
        (type == 12 && n == 2 && r->size && mtic_word(p) == mtic_word(offer+6))) return DONGLE_RPC_ERROR_STALE;
    if (staged || !r->awaiting) return 0;
    switch (r->phase) {
        case MTIC_SYNC:
            if (type != 0 || n) return 0;
            r->phase = MTIC_PROTOCOL;
            break;
        case MTIC_PROTOCOL:
            if (type != 2) return 0;
            if ((n != 4 && n != 6) || mtic_word(p) ||
                !((mtic_word(p+2) == 5 && n == 4) || (mtic_word(p+2) == 6 && (n == 4 || !mtic_word(p+4)))))
                return DONGLE_RPC_ERROR_UNSUPPORTED;
            r->status[DONGLE_MTIC_STATUS_OFFSET_PROTOCOL] = p[3];
            r->phase = MTIC_MODEL;
            break;
        case MTIC_MODEL:
            if (type != 0xffff) return 0;
            if (n != sizeof(model)+5 || memcmp(p, model, sizeof(model)) ||
                (memcmp(p+sizeof(model), "A3063", 5) && memcmp(p+sizeof(model), "A3064", 5)))
                return DONGLE_RPC_ERROR_UNSUPPORTED;
            memcpy(r->status+DONGLE_MTIC_STATUS_OFFSET_MODEL, p+sizeof(model), 5);
            r->phase = MTIC_VERSION;
            break;
        case MTIC_VERSION:
            if (type != 4 || n != 26 || mtic_number(p+2) != 5) return 0;
            if (mtic_word(p) || mtic_number(p+6) != 16 || !mtic_number(p+10)) return DONGLE_RPC_ERROR_TRANSPORT;
            memcpy(r->status+DONGLE_MTIC_STATUS_OFFSET_ACTIVE_VERSION, p+10, 16);
            r->phase = MTIC_OFFER;
            break;
        case MTIC_READING: {
            if (type != 7 || n < 12 || mtic_word(p+2) != mtic_word(offer+6) ||
                mtic_number(p+4) != r->offset || mtic_word(p+8) != r->requested) return 0;
            uint16_t count = mtic_word(p+10);
            if (mtic_word(p) || !count || count > r->requested || count != n-12) return DONGLE_RPC_ERROR_TRANSPORT;
            memcpy(r->chunk, p+12, count);
            r->count = count;
            if (r->offset < sizeof(r->header)) {
                uint32_t left = sizeof(r->header)-r->offset;
                memcpy(r->header+r->offset, p+12, count < left ? count : left);
                const uint8_t *h = r->header;
                if (count >= left && (mtic_number(h) != 2 || mtic_number(h+4) != 44 ||
                    mtic_number(h+8) != r->size || memcmp(h+12, offer+8, 16) ||
                    mtic_number(h+36) != 44 || mtic_number(h+40) != 40u*mtic_word(offer+28)))
                    return DONGLE_RPC_ERROR_TRANSPORT;
            }
            break;
        }
        case MTIC_FINISHING:
            if (type != 15 || n != 4 || mtic_word(p) != mtic_word(offer+6)) return 0;
            if (mtic_word(p+2) != 1) return DONGLE_RPC_ERROR_TRANSPORT;
            r->phase = MTIC_DONE;
            break;
        default: return 0;
    }
    r->awaiting = false;
    return 0;
}

// Only an explicit USB request advances the reader. A short response is
// retained for replay until the host requests the exact following offset.
static uint8_t mtic_request(mtic_reader_t *r, const uint8_t *p, uint16_t n, uint8_t *out, uint16_t cap,
                            uint16_t *len, uint8_t *tx, uint16_t *tx_len, bool staged, uint16_t seq) {
    static const uint8_t query[] = {0xbc,9,0x63,0,0x20,0,0,0,1};
    uint8_t *body = tx+14, *offer = r->status+DONGLE_MTIC_STATUS_OFFSET_ANNOUNCEMENT;
    uint16_t type, size;
    *tx_len = 0;
    switch (p[1]) {
        case DONGLE_MTIC_STATUS_OPERATION_POLL:
            if (n != 6 || cap < sizeof(r->status)) return DONGLE_RPC_ERROR_MALFORMED;
            r->status[0] = DONGLE_MTIC_STATUS_VERSION;
            if (r->phase == MTIC_DONE) r->status[1] = DONGLE_MTIC_STATUS_STATE_DONE;
            else if (r->phase == MTIC_READING && !staged) r->status[1] = DONGLE_MTIC_STATUS_STATE_READY;
            memcpy(out, r->status, sizeof(r->status));
            *len = sizeof(r->status);
            if (staged || r->awaiting) return 0;
            switch (r->phase) {
                case MTIC_SYNC: type = 0; size = 0; break;
                case MTIC_PROTOCOL: type = 1; size = 2; mtic_put(body, 7); break;
                case MTIC_MODEL: type = 0xffff; size = sizeof(query); memcpy(body, query, size); break;
                case MTIC_VERSION: type = 3; size = 4; mtic_put(body, 0); mtic_put(body+2, 5); break;
                case MTIC_OFFER:
                    if (!r->size) return 0;
                    type = 13; size = 30; memcpy(body, offer, size);
                    r->phase = MTIC_READING;
                    break;
                default: return 0;
            }
            break;
        case DONGLE_MTIC_STATUS_OPERATION_READ: {
            if (n != 10 || r->phase != MTIC_READING) return DONGLE_RPC_ERROR_MALFORMED;
            uint32_t offset = dongle_u32(p+6);
            if (offset >= r->size) return DONGLE_RPC_ERROR_MALFORMED;
            if (offset == r->offset && r->count) {
                if (cap < 4u+r->count) return DONGLE_RPC_ERROR_MALFORMED;
                dongle_put32(out, offset);
                memcpy(out+4, r->chunk, r->count);
                *len = 4+r->count;
                r->delivered = true;
                return 0;
            }
            if (offset != r->offset+r->count || (r->count && !r->delivered)) return DONGLE_RPC_ERROR_STALE;
            if (r->awaiting || staged) return 0;
            r->offset = offset;
            r->count = 0;
            r->delivered = false;
            uint32_t left = r->size-offset;
            r->requested = left < DONGLE_MTIC_STATUS_MAX_CHUNK ? left : DONGLE_MTIC_STATUS_MAX_CHUNK;
            type = 6; size = 8;
            memcpy(body, offer+6, 2);
            mtic_put(body+2, offset >> 16);
            mtic_put(body+4, (uint16_t)offset);
            mtic_put(body+6, r->requested);
            break;
        }
        case DONGLE_MTIC_STATUS_OPERATION_FINISH:
            if (n != 6 || !r->delivered || r->offset+r->count != r->size) return DONGLE_RPC_ERROR_MALFORMED;
            if (r->phase == MTIC_FINISHING || r->phase == MTIC_DONE) return 0;
            if (staged || r->awaiting || r->phase != MTIC_READING) return DONGLE_RPC_ERROR_BUSY;
            type = 9; size = 4;
            memcpy(body, offer+6, 2);
            mtic_put(body+2, 1);
            r->phase = MTIC_FINISHING;
            break;
        default: return DONGLE_RPC_ERROR_UNSUPPORTED;
    }
    memcpy(tx, (const uint8_t[]){4,0,4,0,0x4f,0}, 6);
    tx[6] = size+6;
    tx[7] = 0;
    mtic_put(tx+8, type);
    mtic_put(tx+10, size);
    mtic_put(tx+12, seq);
    *tx_len = 14+size;
    r->awaiting = type != 13;
    return 0;
}
