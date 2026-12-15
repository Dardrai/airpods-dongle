// SPDX-License-Identifier: GPL-3.0-only
#include "btstack.h"
#include "dongle_finder.h"
#include "btstack_ble_scan.h"
#include "btstack_aacp.h"
#include "btstack_hci.h"
#include "../tinyusb/dongle_protocol.h"
#include "../tinyusb/dongle_client.h"
#include <limits.h>

#define LEASE_MS ((unsigned)DONGLE_NEARBY_FINDER_LEASE_MILLISECONDS)
#define RECENT_MS ((unsigned)DONGLE_NEARBY_FINDER_OLD_READING_AFTER_MILLISECONDS)
static bool active,heard;
static uint8_t owner,pair[6],irk[16];
static uint32_t session,matches;
static uint64_t lease,heard_at;
static int16_t readings[7];
static int32_t smoothed,history[5];
static unsigned reading_count,reading_next,history_count,history_next;
typedef struct { uint64_t at;uint32_t count;uint8_t address[6];bool valid; } seen_t;
static seen_t seen[BLE_SCAN_CACHE_SIZE];

static void clear_readings(void) {
    reading_count=reading_next=history_count=history_next=0;
    smoothed=DONGLE_NEARBY_FINDER_SMOOTHED_RSSI_UNKNOWN;
}
static void clear(void) {
    active=heard=false;matches=0;clear_readings();memset(seen,0,sizeof(seen));
    volatile uint8_t *key=irk;for(unsigned i=0;i<sizeof(irk);i++)key[i]=0;
    memset(pair,0,sizeof(pair));
}
static bool selected_key(uint8_t address[6],uint8_t key[16]) {
    const uint8_t *selected=(const uint8_t *)get_device_addr();
    return selected && aacp_pair_irk(address,key) && !memcmp(selected,address,6);
}
// Control requests can arrive before the next scan poll. Retire the old session
// before checking ownership, reporting its readings or extending its lease.
static bool finder_identity(uint64_t now,uint8_t address[6],uint8_t key[16]) {
    bool valid=selected_key(address,key);
    if(active && (now-lease>=LEASE_MS || !valid || memcmp(address,pair,6) || memcmp(key,irk,16)))clear();
    return valid;
}
static bool check_session(uint64_t now) {
    uint8_t address[6],key[16];
    bool valid=finder_identity(now,address,key);
    memset(key,0,sizeof(key));
    return valid;
}
bool dongle_finder_active(void) { return active; }
uint8_t dongle_finder_start(uint8_t client) {
    if(client>=DONGLE_CLIENT_COUNT)return DONGLE_MALFORMED;
    uint64_t now=dongle_uptime_ms();
    uint8_t address[6],key[16];
    if(!finder_identity(now,address,key)){memset(key,0,sizeof(key));return DONGLE_UNSUPPORTED;}
    if(active && owner!=client){memset(key,0,sizeof(key));return DONGLE_BUSY;}
    clear();memcpy(pair,address,6);memcpy(irk,key,16);memset(key,0,sizeof(key));
    owner=client;active=true;lease=now;
    if(!++session)++session;
    return DONGLE_ACCEPTED;
}
uint8_t dongle_finder_stop(uint8_t client) {
    if(client>=DONGLE_CLIENT_COUNT)return DONGLE_MALFORMED;
    if(active)check_session(dongle_uptime_ms());
    if(active && owner!=client)return DONGLE_BUSY;
    clear();return DONGLE_ACCEPTED;
}
void dongle_finder_disconnect(uint8_t client) { if(active && owner==client)clear(); }
static const uint8_t *proximity(const ble_scan_report_t *r) {
    const uint8_t *record=NULL;
    for(unsigned at=0;at<r->data_length;){
        unsigned n=r->data[at++];
        if (!n) {
            while (at<r->data_length) if (r->data[at++]) return NULL;
            break;
        }
        if(n>r->data_length-at)return NULL;
        if(n>=3 && r->data[at]==0xff && r->data[at+1]==0x4c && r->data[at+2]==0){
            for(unsigned p=at+3;p<at+n;){
                if(at+n-p<2)return NULL;
                unsigned size=r->data[p+1];
                if(size>at+n-p-2)return NULL;
                if(r->data[p]==7) {
                    if (record || size!=25 || r->data[p+2]!=1) return NULL;
                    record=r->data+p;
                }
                p+=size+2;
            }
        }
        at+=n;
    }
    return record;
}
static bool resolves(const ble_scan_report_t *r,const uint8_t identity[16]) {
    if((r->address_type!=1 && r->address_type!=3) || (r->address[0]&0xc0)!=0x40)return false;
    uint8_t key[16],input[16]={0},output[16];
    for(unsigned i=0;i<16;i++)key[i]=identity[15-i];
    memcpy(input+13,r->address,3);btstack_aes128_calc(key,input,output);
    return !memcmp(output+13,r->address+3,3);
}
void dongle_bud_proximity_report(const ble_scan_report_t *report) {
    const uint8_t *p=proximity(report);
    if (!p || p[3]!=0x27 || p[4]!=0x20) return; // Pro 3 bud layout, excluding the separate case advertisement.
    bool activity=aacp_bud_activity_wanted(), lid=(p[5]&0x44)!=0;
    if (!activity && !lid) return;
    uint8_t address[6],key[16];
    if (selected_key(address,key) && resolves(report,key)) {
        // The lid can be visible before the control socket reconnects. Only routing needs that socket.
        if (lid) aacp_pair_lid_observe(p[8],report->received_ms);
        if (activity && aacp_secure_control_peer(address)) aacp_bud_activity(p[10],p[5]);
    }
    memset(key,0,sizeof(key));
}
static void observe(const ble_scan_report_t *r,unsigned slot,void *context) {
    uint64_t now=*(uint64_t *)context;
    if(slot>=BLE_SCAN_CACHE_SIZE || r->data_length>BLE_SCAN_DATA_MAX)return;
    seen_t *s=&seen[slot];
    if(s->valid && s->count==r->reports && s->at==r->received_ms && !memcmp(s->address,r->address,6))return;
    s->valid=true;s->count=r->reports;s->at=r->received_ms;memcpy(s->address,r->address,6);
    if(!r->rssi_valid || r->rssi < -126 || r->rssi > 20 ||
        now-r->received_ms>RECENT_MS || !proximity(r) || !resolves(r,irk))return;
    if(heard && r->received_ms<heard_at)return;
    if(!heard || r->received_ms-heard_at>10000)clear_readings();
    readings[reading_next]=r->rssi;reading_next=(reading_next+1)%7;
    if(reading_count<7)++reading_count;
    int16_t sorted[7];memcpy(sorted,readings,reading_count*sizeof(*sorted));
    for(unsigned i=1;i<reading_count;i++){
        int16_t value=sorted[i];unsigned j=i;
        while(j && sorted[j-1]>value){sorted[j]=sorted[j-1];--j;}sorted[j]=value;
    }
    int32_t median=(int32_t)sorted[reading_count/2]*256;
    smoothed=smoothed==DONGLE_NEARBY_FINDER_SMOOTHED_RSSI_UNKNOWN?median:(smoothed*7+median*3)/10;
    history[history_next]=smoothed;history_next=(history_next+1)%5;
    if(history_count<5)++history_count;
    heard=true;heard_at=r->received_ms;++matches;
}
void dongle_finder_poll(void) {
    if(!active)return;
    uint64_t now=dongle_uptime_ms();
    check_session(now);
    if(!active)return;
    ble_scan_stats_t stats;ble_scan_get_stats(&stats);
    if(stats.pause_reasons || !stats.scan_requested)return;
    ble_scan_visit(observe,&now);
}
uint16_t dongle_finder_snapshot(uint8_t client,uint8_t *out,uint16_t cap) {
    if(!out || cap<DONGLE_NEARBY_FINDER_SIZE || client>=DONGLE_CLIENT_COUNT)return 0;
    uint64_t now=dongle_uptime_ms();
    bool identity=check_session(now);
    if(active && owner!=client)return 0;
    if(active)lease=now;
    ble_scan_stats_t stats;ble_scan_get_stats(&stats);
    memset(out,0,DONGLE_NEARBY_FINDER_SIZE);out[DONGLE_NEARBY_FINDER_OFFSET_VERSION]=DONGLE_NEARBY_FINDER_VERSION;
    uint64_t age=heard?now-heard_at:UINT64_MAX;
    uint8_t *state=out+DONGLE_NEARBY_FINDER_OFFSET_STATE;
    *state=!active?DONGLE_NEARBY_FINDER_STATE_STOPPED:stats.pause_reasons?DONGLE_NEARBY_FINDER_STATE_PAUSED:
        !heard?DONGLE_NEARBY_FINDER_STATE_LISTENING:age>RECENT_MS?DONGLE_NEARBY_FINDER_STATE_OLD_READING:
        DONGLE_NEARBY_FINDER_STATE_HEARD;
    if(identity)*state|=DONGLE_NEARBY_FINDER_IDENTITY_AVAILABLE_FLAG;
    out[DONGLE_NEARBY_FINDER_OFFSET_RSSI]=heard?(uint8_t)readings[(reading_next+6)%7]:DONGLE_NEARBY_FINDER_RSSI_UNKNOWN;
    if(active && !stats.pause_reasons && age<=10000 && history_count==5){
        int32_t delta=smoothed-history[history_next];
        out[DONGLE_NEARBY_FINDER_OFFSET_TREND]=delta>=768?DONGLE_NEARBY_FINDER_TREND_STRONGER:
            delta<=-768?DONGLE_NEARBY_FINDER_TREND_WEAKER:DONGLE_NEARBY_FINDER_TREND_STEADY;
    }
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_LAST_HEARD_AGE_MILLISECONDS,
        heard?dongle_age_ms(now,heard_at):DONGLE_NEARBY_FINDER_AGE_UNKNOWN);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_MATCHED_REPORTS,matches);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_PAUSE_FLAGS,stats.pause_reasons);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_SESSION,session);
    dongle_put32(out+DONGLE_NEARBY_FINDER_OFFSET_SMOOTHED_RSSI,(uint32_t)smoothed);
    return DONGLE_NEARBY_FINDER_SIZE;
}
