# AirPods Dongle guides

Start with [USB setup](../README.md#set-up-usb-audio) and
[feature availability](../README.md#feature-availability). Use the CLI from
the same release as the Pico firmware.

## Using the dongle

| Task | Guide |
| --- | --- |
| Connect a pair or switch hosts | [Button and LED](../README.md#button-and-led), [manual and automatic reconnect](CLI.md#reconnect-policy), [phone relay](../README.md#bluetooth-music-relay) |
| Check a reading or change a setting | [CLI commands](CLI.md#commands), [values](CLI.md#setting-values) and [model checks](SETTINGS-PARITY.md) |
| Update the Pico | [Install the UF2](../README.md#set-up-usb-audio) or [enter the bootloader over USB](USB-CONTROL.md#usb-bootloader-entry) |
| Update the AirPods | [Models](CLI.md#update-support), [preparation](CLI.md#prepare-for-either-update), [earbuds](CLI.md#update-both-earbuds), [case](CLI.md#update-only-the-charging-case) and [NTPods updater](https://github.com/Ripthulhu/ntpods/blob/dongle-only/docs/PICO-DONGLE.md#airpods-firmware) |
| Tune playback | [Game Mode target](CLI.md#game-mode-receiver-buffer), [host volume](HOST-VOLUME.md) and [Windows spatial audio](../README.md#windows-spatial-audio) |
| Inspect a failure | [Motion, receiver and stored reports](CLI.md#motion-and-receiver-diagnostics), [microphone timing](CLI.md#high-quality-microphone-timing) and [late packets](AUDIO-CONTINUITY.md#single-late-usb-packet) |
| Save hearing settings | [Read-only backup and comparison](CLI.md#hearing-profile-backup) |

## Firmware and client development

- [Build and test](BUILD.md) the Pico firmware with the SDK and patches used by CI.
- [Control protocol](../protocol/README.md) maps tasks to reports and
  describes how to update the generated definitions, NTPods exports and
  shared test vectors.
- [USB reports](USB-CONTROL.md) cover discovery, sessions, paging, motion,
  AirPods updates and diagnostics. The [typed feature table](CONTROL-EXTENSIONS.md#settings-rpc-additions)
  covers feature IDs 1–34.
- [Bluetooth relay and audio ownership](PHONE-TRANSPORT.md) explains the
  difference between a phone paired to the Pico and a phone sharing the buds.
- [AAC-ELD](../aac-eld-apple.md), [USB continuity](AUDIO-CONTINUITY.md),
  [Game Mode and feedback](GAME-TRANSITION.md) and [CYW43 transport](CYW43-TRANSPORT.md)
  trace audio from the host to the radio.
- [LibrePods comparison](ANDROID-PROTOCOL-PARITY.md) covers shared protocol
  behavior and work that needs a host app. [Implementation notes](IMPLEMENTATION.md)
  track differences from the original forks.

## Release history and evidence

[Release notes](releases/) describe individual builds. Earlier
[volume measurements](VOLUME-EVIDENCE.md), [transport audit](AUDIT.md),
[development history](HISTORY.md) and [validation records](archive/) describe
the versions tested at the time. For current defaults and commands, use the
guides above.
