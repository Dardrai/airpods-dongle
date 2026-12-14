# AAC-ELD playback

The Pico sends 48 kHz stereo in 10 ms access units. USBPods supplied the
original vendor codec. NTPods provided the reference for packet validation,
priming and recovery. See [USB return and recovery](docs/AUDIO-CONTINUITY.md#usb-return-and-recovery)
for the sequence after a phone handoff or a long pause.

## Negotiation

Apple's A2DP vendor codec uses vendor `0x004C` and codec `0x8001`. Its 14-byte
codec information starts with:

```text
4C 00 00 00 01 80   Vendor and codec, little-endian
00 80               AAC-ELD object-type bitmap
00 84               Selected 48 kHz stereo configuration
00                  Reserved
83 E8 00            Variable-rate permission, 256000 bits/s wire ceiling
```

Capabilities can advertise both channels and the variable-rate permission bit.
The selected configuration retains that permission when the peer supports it,
independently of the local CBR/VBR encoder choice. The wire ceiling is capped by
both peers; a requested lower local rate does not reduce that permission.
CBR reserves one alignment byte per 10 ms access unit, allowing a 255200 bits/s
local budget under the 256000 wire ceiling. Lower local requests remain unchanged
when they fit. Profile status reports requested and effective local rates; the
wire field is a separate ceiling, not a measurement of encoded throughput.

A fixed-only peer uses fixed CBR at the selected rate, without live adaptation.
That path is also the fallback when variable permission leaves insufficient
headroom for 128 kbps CBR. Actual VBR encoding requires variable permission;
unsupported combinations and rates below 128 kbps are rejected.

| Encoder parameter | Selected value |
| --- | --- |
| Audio object type | 39, ER AAC-ELD |
| PCM input | 48 kHz stereo Q31 after float buffering/resampling |
| Frame length | 480 samples per channel, 10 ms |
| Bitrate | Requested CBR/VBR mode, bounded by the selected wire ceiling |
| Audio bandwidth | Configured CBR ceiling (20 kHz default); ceiling-based VBR |
| SBR | Off |
| Afterburner | Off |
| Transport | Raw access units |

Changing SBR requires a separate encoder and wire check. The variable-rate
permission does not silently enable actual VBR encoding. A host-reported PCM bit
depth does not establish the compressed stream's effective resolution.

## Encoder bandwidth and precision

USB playback accepts [three PCM formats](docs/AUDIO-CONTINUITY.md#usb-formats).
The Pico buffers and resamples in binary32, then converts directly to Q31
for AAC-ELD. The AAC-LC and SBC adapters take 16-bit input. The microphone
decoder rounds and saturates its output to signed 16-bit PCM.

At 255.2 or 256 kb/s CBR, a quiet tone can lose detail when the other
channel is much louder. The encoder keeps extra precision in sparse bands
where the masking threshold would otherwise round to zero. See the
[codec checks](https://github.com/Ripthulhu/airpods-dongle/blob/main/tools/codec_probe/README.md)
for both channel orders, decoded levels and bitrate changes.

| Rate control | Bandwidth selection |
| --- | --- |
| CBR | `AACELD_CBR_BANDWIDTH` defaults to 20000 Hz. Set 16000, 18000 or 0 for comparisons. Zero lets FDK recompute bandwidth as the bitrate changes. |
| VBR | A local bitrate ceiling up to 128 kb/s selects 15500 Hz. Up to 160 kb/s selects 17500 Hz. Higher ceilings select 20000 Hz. The choice holds until encoder initialization. |

Read `AACENC_BANDWIDTH` for the effective bandwidth and `AACENC_SBR_MODE`
for SBR. A requested `userSbrEnabled` of 255 means automatic selection.
The bandwidth ceiling alone cannot predict the acoustic cutoff or the
detail retained at lower bitrates.

[Earlier codec measurements](docs/archive/2026-10-usb-audio.md#encoder-bandwidth-and-precision)
cover the transition from S16 to Q31 and the original bandwidth comparisons.

## Packet framing

Each access unit has a four-byte header:

```text
Byte 0: B0 | ((sequence >> 8) & 0F)
Byte 1: sequence & FF
Byte 2: 10 | ((access_unit_size >> 8) & 0F)
Byte 3: access_unit_size & FF
```

The sequence wraps at 12 bits. The implementation caps an access unit at
2047 bytes and also checks the complete header plus payload against the actual
negotiated media MTU. Packets contain at most three access units. The RTP
timestamp advances by 480 per access unit accepted by the Bluetooth stack, using
the inherited 48 kHz sample clock. Failed sends retain the packet and timestamp.

Steady USB playback sends one access unit per packet. A retained low-latency
target also limits the USB silence tail and relay handoff to one
unit per packet. Closing the USB playback endpoint does not by itself suspend
AVDTP or restore the receiver target. The cap therefore remains through a
pending Game Mode Off request until a fresh report confirms the 150 ms restore.

Mac captures reported in upstream research use different timestamp behavior.
Their clock and SSRC choices remain comparison inputs; this firmware preserves
the fork's clock until a controlled radio comparison verifies the whole lifecycle.

## Start and recovery

A confirmed AVDTP Start schedules 100 ms of encoded silence. Source PCM stays
queued in the bounded buffer, followed by the normal playback reserve.
Overflow discards old whole stereo frames rather than replaying a stale backlog.

If a prepared packet cannot be sent for 200 ms, the firmware requests transport
recovery through Suspend. Only a confirmed Suspend permits encoder-history reset,
followed by Start. In the release build, a confirmed USB AAC-ELD Suspend and Start on
the same media channel reset the RTP sequence and 12-bit Apple access-unit
number to 1 and the media timestamp to 0. An encoder reset alone preserves
all three. A new channel initializes its own counters. A rejected request or
three-second recovery timeout closes the connection. It does not fabricate a
successful restart.

The SDK patch keeps AACP and signaling non-flushable. When the controller
supports that distinction, media alone gets a 200 ms automatic flush timeout.
Controller handling of that timeout still needs a USB Bluetooth capture.

## Low-latency continuity

The receiver target (60 ms by default), 20 ms USB PCM reserve, 30 ms
sender deficit threshold and 60 ms transport stall tolerance are independent.
During steady, owned USB AAC-ELD playback
with the low target confirmed, the sender now measures elapsed time against the
audio duration in packets accepted by the Bluetooth stack. Faster submissions
of retained PCM repay this deficit. After 30 ms above budget, a falling
deficit gets up to one final 10 ms packet interval to reach the budget.
Otherwise the sender invokes the existing confirmed Suspend/Start recovery.
Priming, microphone use and finite target adjustments do not participate
in this check. A Game Mode Off write does not clear an already-latched recovery
decision.

This changes neither the 480-frame access-unit duration nor the accepted-packet
numbering introduced in 0.1.75. Elapsed time does not create RTP skips, and a
refused send keeps its packet identity. Off still requests 150 ms and performs
its bounded refill. Writing that target does not restart the encoder.

Trace event 14, `usb_phase_deficit`, records the accepted-audio deficit and how
long it remained over budget. See the [trace layout](docs/AUDIO-CONTINUITY.md#trace-protocol)
and the [0.1.76 investigation](docs/archive/2026-12-10-low-latency-continuity.md)
for the failing-before regressions and release-configuration tests. These are
sender timing measurements. Actual receiver occupancy, packet-loss concealment
and audible recovery remain unverified on hardware.
