# Testing the version 2 prototype

This branch is an experiment for the [MeshCore version 2 proposal](https://github.com/jasonkresch/meshcore-v2-proposal). It is not a MeshCore release. Please don't report problems with it to the MeshCore developers.

> **Do not rely on the encryption yet.** Nobody has reviewed it, and it has been tested on a PC much more than on radios.

> **Keep it on a frequency of its own for now.** The rules for relaying were tried on simulated networks and on a PC, not on radios. All test devices need the same version of this firmware: messages from earlier test builds are not always understood.

What it adds to MeshCore 1.19 (`dev` of 26 December 2026):

| | Where | What you should notice |
|---|---|---|
| Retry at each hop ([MeshCore PR #2670](https://github.com/meshcore-dev/MeshCore/pull/2670) by Florian Sager, his code) | all | fewer messages that need the app to try again |
| Detours around a silent repeater | repeater | a message still arrives when a repeater on its way is switched off |
| Taking turns, and leaving out relays that nobody needs | repeater | `get relay.cancel` counts them, but not in the first 15 hours |
| Home repeater: whoever hears few repeaters tells the best one, and that one never stays silent | companion, room server, sensor | `get home.repeater` |
| Better start: a flood is sent again if no repeater is heard passing it on | all | fewer messages for which the app says that nobody has heard them. `get flood.resend` counts them |
| Automatic limit: the busier the channel, the fewer repeaters a flood crosses | repeater, room server | nothing on a quiet channel. `get flood.auto` shows how busy it is |
| Height and gain of the antenna in adverts, for maps | repeater, room server, sensor | `get antenna`. Enter them with `set antenna.height 12` and `set antenna.gain 5`. With a GPS and `gps advert share`, the altitude is sent by itself |
| Channel sensing (`cad`) is on | all | switched on once at the first start, and then as you set it |
| Private messages in version 2 | companion | `[v2]` beside the sender's name on the screen, once both sides have this firmware |
| Fresh keys now and then | companion | nothing. `get v2 <name>` shows how often |
| Version 2 packets sent as such, instead of inside version 1. Only for private messages, and only where repeaters pass them on | all | `get v2.native` counts them |
| Secure and signed group channels. Always inside version 1 packets, so that old repeaters forward them | companion | see [below](#secure-group-channels) |

Repeater logins, requests, commands and telemetry still work as in version 1. The phone app needs no change.

## The files

| File name starts with | For |
|---|---|
| `RAK_4631_companion_radio_ble_v2_test` | a node that you use with the phone app over Bluetooth |
| `RAK_4631_companion_radio_usb_v2_test` | the same over USB, for a computer |
| `RAK_4631_repeater_v2_test` | a repeater |
| `RAK_4631_room_server_v2_test`, `RAK_4631_sensor_v2_test` | a room server or sensor. All that is new there is channel sensing, hop retries, the home repeater, the better start, and in the room server the limit for floods |

They are for the RAK4631 and devices built on it, such as the WisMesh Pocket. GitHub builds them for every change: open the latest run of [Version 2 prototype](../../../actions/workflows/v2-prototype.yml) and scroll down to *Artifacts* (you have to be signed in).

**Frequency.** On a device that never ran MeshCore, these builds start at 917.525 MHz, bandwidth 62.5 kHz, SF7, CR5. That lies in the 902 to 928 MHz band used in North America, away from the usual MeshCore channel there, so that tests don't disturb your local mesh. Elsewhere, change it in `variants/rak4631/platformio.ini` and build again, because a repeater sends an advert as soon as it starts. A device that already ran MeshCore keeps its settings. Set all test devices to the same values, and keep them off the public channel until you trust the result.

## Installing from the browser

In Chrome or Edge on a computer, open the [flasher page](https://jasonkresch.github.io/MeshCore/). It installs the same files over USB, and has a form for setting up a repeater and a console.

## Installing by hand

1. Screw the antenna on. Transmitting without one can damage the radio.
2. If the device ran MeshCore before, export its private key in the app if you want to keep the identity.
3. Connect it by USB and press **Reset** twice, quickly. A drive appears, named `RAK4631` or similar. The file `INFO_UF2.TXT` on it should say `S140 6.1.1`. If it names another version, stop: these files won't start on it.
4. If it ran Meshtastic, first erase its storage: copy `Flash_erase-nRF32_softdevice_v6.uf2` from the [MeshCore flasher](https://flasher.meshcore.io) to the drive, wait for the restart, and press Reset twice again.
5. Copy the `.uf2` file to the drive. The device restarts by itself.

To go back, do the same with the normal MeshCore or Meshtastic file.

**Companion.** Connect in the MeshCore app. The Bluetooth PIN is shown on the screen, or is 123456. Set a name.

**Repeater.** Use the form on the flasher page, or open the USB port in a serial terminal at 115200 baud and enter:

```
set name Test repeater
password <something of your own>
set radio 917.525,62.5,7,5
reboot
```

## What to try

Send a flood advert from every companion after installing, because the advert is what tells the others about version 2. If the app is set to add contacts by hand, add the others and then let them advertise once more.

**1. Does it upgrade by itself?** Send a message each way between two companions with this firmware. Wake the screen of the receiving one: the name should read `Alice [v2]`. The app shows the message, and "delivered" to the sender, as always.

**2. Old and new together.** Put the normal MeshCore 1.19 on one companion. Messages between it and the others should work both ways, without `[v2]`.

**3. Through the repeater.** Move two companions so far apart that they only reach each other through the repeater. Repeat test 1 with the new repeater firmware, and if you have the patience with the normal one. Both should pass version 2 on.

**4. Weak signal.** At a distance where messages sometimes fail, send 20 messages with `max.resend` at 2 (as installed) and 20 with `set max.resend 0` on every device. Compare how many are delivered.

**5. Restart.** Switch both companions off and on, and send again. It should still say `[v2]`, without new adverts.

**6. Going back.** Install the normal firmware on one companion that has already used version 2. Until it sends an advert, the others refuse its messages, and it cannot read theirs. After that everything should work in version 1.

**7. A repeater fails.** Put two repeaters between two companions, both within reach of both. Write a few messages, then switch off the repeater that `get maps` or the app shows in the route. The next message should still arrive, a few seconds later than usual. On a repeater that had to go around another one, `get detours` counts it.

**8. Leaving out relays.** This needs three or more repeaters within reach of each other. Enter `set relay.cancel now` on each, wait an hour until all have exchanged two maps (or enter `send.map` on each twice), and send group messages. `get relay.cancel` counts the relays left out. Every companion should still receive every message, wherever it is. **If one doesn't, that is the most valuable thing you can report,** with the answers of `get maps` and `get relay.cancel` from the repeaters around it.

**9. Fresh keys.** After about four messages back and forth, `get v2 <name>` should say `keys renewed: 1 times` on both sides. Restart one side in the middle of it and try again.

**10. Native version 2 packets.** The first flood to a contact is always carried inside version 1. After its answer, a companion sends the next ones as version 2 packets, if at least half of the repeaters around both companions are new. To cause a flood, reset the path in the app before you send. `get v2.native` counts these floods, and how many were confirmed. `get v2 <name>` shows how often this contact gets one.

**11. An old repeater in the way.** Do test 10 with a repeater between the companions that has normal firmware, if possible version 1.13 or older, and enter `set v2.flood v2` on both companions. The first attempt at a private message is lost there, and the second one should arrive. With `set v2.flood auto`, fewer and fewer first attempts should be native. Messages in a `v2:` channel should all arrive at the first attempt, because they are always carried inside version 1.

**12. Long messages.** The longest the app allows, and some with emoji or non-Latin letters.

**13. Better start.** Go to a place where the app often says that no repeater has heard your message. Send 20 group messages with `set flood.resend off` on the companion, and 20 with `on`. Compare how many arrive at a second companion beyond the repeater. `get flood.resend` tells how often a packet was sent again. Right beside the repeater, it should hardly ever happen. If it does, please report that: then the companion doesn't hear the repeater well enough, or doesn't wait long enough.

**14. How busy is the channel?** This number decides how far floods travel, and it has only been tried on a PC. Enter `get flood.auto` on a repeater:

- While nobody sends anything, it should be close to 0%. **If it is above 5%, please report it,** with the name of the device: the radio then takes noise for packets.
- While somebody sends one long message after another, it should be about the share of the time that you hear or see transmissions. It is an average over about a minute.
- If you have a receiver with a waterfall display, compare the two.

**15. The limit.** With only a few test devices, the channel never gets busy. To see the limit at work, enter `set flood.busy 10` on all repeaters. You need three or more repeaters in a row, each out of reach of the one after the next. While the channel is in use for more than 30% of the time, the first two repeaters pass a group message on and the third one drops it. The flood of a private message still gets through. `get flood.auto` counts what was not passed on. Afterwards, enter `set flood.busy 60`.

## Secure group channels

The name of a channel decides. This works with today's app, because the name travels with the channel's key when you share it as a link or QR code:

| The name begins with | What it means |
|---|---|
| `v2:` | The group's messages use version 2: proper encryption, and no replays. Everybody in it needs this firmware |
| `v2s:` | Also, each message is signed by its author. Without a valid signature from a contact of yours, the name is shown as `A1B2 (unknown)` |

Create a private channel called, for example, `v2:family` with a random key in the app, and share it with the others. Members with other firmware see nothing, and what they write is not shown. A signed message can have up to 101 characters. Names come from your contacts, so you see `A1B2` instead of a name for somebody whose advert you haven't received.

## Looking inside

These commands show what a companion is doing:

| Command | Answer |
|---|---|
| `get v2` | on or off, how many contacts get version 2, and counts of messages |
| `get v2 Alice` | what the next message to Alice will use, the counters, and how often keys were renewed |
| `set v2 off` | use version 1 only. Send an advert afterwards |
| `v2.restart Alice` | begin anew with Alice, if nothing gets through any more |
| `get v2.native`, `set v2.native off` | whether private messages may be sent as native version 2 packets, how many repeaters are ready for that, and how many native floods were confirmed |
| `get v2.flood`, `set v2.flood v1` | how the first flood of a private message is sent. `auto`: whichever works for this contact. `v1`: always carried inside version 1, which every repeater passes on. `v2`: always native, which finds better routes, but stops at old repeaters |
| `get home.repeater`, `set home.repeater off` | which repeater you depend on, and whether to tell it |
| `get flood.resend`, `set flood.resend off` | how often a flood was sent again because no repeater was heard passing it on |

There are two ways to enter them:

- With [meshcore-cli](https://github.com/meshcore-dev/meshcore-cli) on a computer, over Bluetooth or USB: `meshcore-cli cli "get v2"`
- In the console of the flasher page, or any serial terminal: restart the companion, hold its button down within the first 8 seconds until "CLI Rescue" appears on the USB port (115200 baud), then type. Restart it when done.

And a repeater, in a serial terminal or by remote management:

| Command | Answer |
|---|---|
| `get maps` | the neighbours, how well each is heard, how well it hears this repeater, and the number of links in its map |
| `get relay.cancel` | the setting, how many depend on this repeater, and how many relays were left out |
| `set relay.cancel off` | relay everything, as today |
| `set relay.timing manual` | use `txdelay` and `rxdelay` again |
| `set maps off` | send no maps. Then it relays everything, and takes no detours |
| `get detours` | how often it went around a silent repeater |
| `get flood.auto`, `set flood.auto off` | how much of the time the channel is in use, how many repeaters a group message may have crossed, and how many floods were not passed on |
| `get flood.busy`, `set flood.busy 60` | the use of the channel, in percent, at which a group message may have crossed 3 repeaters |
| `get flood.resend`, `set flood.resend off` | how often a flood was sent again because no other repeater was heard passing it on |
| `get antenna` | the height and gain that its adverts state |
| `get v2.native`, `set v2.native off` | how many repeaters are ready for native version 2 packets, and whether this one is |

In the answer to `get v2`, `repeats` counts further attempts at a message that had already arrived, which were shown only once. `v1 refused` counts version 1 messages in the name of a contact that uses version 2; it should stay 0 except in test 6, or after somebody removed a contact and added it again. `unreadable` counts messages that seemed to be for this radio, but open with none of its keys. If it says `SELF-TEST FAILED`, the encryption gave a wrong result at start and version 2 stays off: please report that. `stack` is the least memory that was ever left to the main program. Please report it if it drops below 500.

A message in a chat that begins with `[Notice from your own radio]` is just that. It tells you that a contact has started over with new keys, or has gone back to old firmware. Apps have no better place for it yet.

## Known limits

- Requests, logins, commands and telemetry still use version 1.
- Where there is no repeater, every flood is sent three times. That costs some battery. `set flood.resend off` prevents it.
- The automatic limit counts what the radio recognises as LoRa, and other signals 12 dB above the noise. Weak packets that destroy each other are not noticed, so the real use can be higher. A repeater with `powersaving` on sleeps between packets and then counts only those that it could read.
- Keys are renewed with up to 32 contacts. With any others, the long-term keys stay in use.
- Erased keys may remain in flash storage until its pages are used again.
- After removing a contact and adding it again, old messages from that contact, recorded by someone, could be shown once more.
- If the storage is erased and the identity restored, the clock must be right before the first message is sent. The app sets it on connecting.
- Anybody can write repeaters' names into the path of a packet. Somebody close to a repeater, with a signal as strong as one of its neighbours, can make it believe that a packet has been relayed. Then it may leave out its own relay. It takes a transmitter on the spot, and `set relay.cancel off` prevents it.
- Repeaters recognise a native version 2 packet by its last 8 bytes, and cannot check whether it is genuine. Somebody who sends a damaged copy with the same last 8 bytes can keep repeaters from forwarding the real one. The next attempt has other bytes. Packets inside version 1 are not affected.
- A radio identifies the repeaters on a route by 2-byte IDs. A route that was found inside version 1 has 1-byte IDs, which is the default, so messages on it go inside version 1. A route that was found by a native flood has 2-byte IDs.
- If the same identity is used on two radios, both need this firmware. Otherwise the version 1 messages of the older one are refused.
- The marker byte (`F2`), the advert bits and the control packets (`A0`, `B0`) are not agreed with the MeshCore developers and may change. Then all test devices need the new firmware.

## How it was tested so far

[`test/v2_network`](../test/v2_network) runs the real message code of this branch, of version 1.19.0 and of version 1.13.0 on one simulated radio network: every combination of old and new, lost frames, restarts at every point of a key renewal, failing or lost storage, changed, forged and repeated frames, repeaters that die, people who move, old repeaters that a sender does not know about, how senders learn whether native floods get through, floods that are lost at their start, and how far each kind of flood gets on channels between 0 and 80% full. [`test/v2_crypto`](../test/v2_crypto) checks the cryptography against published test vectors. [`test/v2_storage`](../test/v2_storage) cuts the power at every step of saving. [`test/flasher`](../test/flasher) compares the web flasher with Adafruit's own tool. None of them says anything about timing on the air, range, or how it does on a busy channel.

Written with Claude (Anthropic).
