# Testing the version 2 prototype

This guide explains how to install and test the prototype firmware of the [MeshCore version 2 proposal](https://github.com/jasonkresch/meshcore-v2-proposal). It is written for people who have spare RAK4631 radios and want to help test.

This branch is an experiment. It is not a MeshCore release. Please don't report problems with it to the MeshCore developers. Report them in the [proposal repository](https://github.com/jasonkresch/meshcore-v2-proposal/issues) instead.

> **Don't rely on the encryption yet.** Nobody has reviewed it independently, and it has been tested on a PC much more than on radios.

> **Test on a frequency of your own first.** The rules for relaying were tested on simulated networks and on a PC, but not on radios. All test devices need the same version of this firmware, because messages from earlier test builds are not always understood. [Moving to the live network](#moving-to-the-live-network) describes when and how to test together with other people's radios.

## What the prototype adds

The prototype is based on MeshCore 1.19 (the `dev` branch of December 30, 2026). It adds the following:

| Function | Which nodes | What you should notice |
|---|---|---|
| Retries at each hop ([MeshCore PR #2670](https://github.com/meshcore-dev/MeshCore/pull/2670) by Florian Sager, with his code) | All | Fewer messages for which the app has to try again |
| Detours around a repeater that doesn't respond | Repeaters | A message still arrives when a repeater on its route is switched off |
| Relay order, and leaving out relays that nobody needs | Repeaters | `get relay.cancel` counts the relays that were left out, but none in the first 15 hours after a start |
| Home repeater: a radio that hears few repeaters tells the best one that it depends on it, and that repeater then never leaves out a relay | Companions, room servers, sensors | `get home.repeater` |
| Flood resend: a flood is sent again if no repeater is heard relaying it | All | Fewer messages for which the app says that no repeater heard them. `get flood.resend` counts how often a flood was sent again |
| Flood limit: the busier the channel, the fewer repeaters a flood crosses | Repeaters, room servers | Nothing on a quiet channel. `get flood.auto` shows how busy the channel is |
| Forwarding packets of newer versions, instead of dropping them | Repeaters | Nothing, until somebody sends such packets |
| Height and gain of the antenna in adverts, for maps | Repeaters, room servers, sensors | `get antenna`. Enter the values with `set antenna.height 12` and `set antenna.gain 5`. With a GPS and `gps advert share`, the altitude is sent automatically |
| Channel sensing (`cad`) is on | All | Turned on once at the first start. After that, it stays as you set it |
| Private messages in version 2 | Companions | `[v2]` next to the sender's name on the screen, once both sides have this firmware |
| New keys from time to time | Companions | Nothing. `get v2 <name>` shows how often keys were renewed |
| Native version 2 packets, instead of version 2 messages wrapped in version 1 packets. Only for private messages, and only where the repeaters can forward them | All | `get v2.native` counts them |
| Secure and signed group channels. Their messages are always wrapped in version 1 packets, so that repeaters with older firmware forward them | Companions | See [Secure group channels](#secure-group-channels) |

Logins, requests, commands and telemetry to repeaters still work as in version 1. The phone app needs no change.

## The files

| The file name starts with | Use it for |
|---|---|
| `RAK_4631_companion_radio_ble_v2_test` | A radio that you use with the phone app over Bluetooth |
| `RAK_4631_companion_radio_usb_v2_test` | The same, connected to a computer over USB |
| `RAK_4631_repeater_v2_test` | A repeater |
| `RAK_4631_room_server_v2_test`, `RAK_4631_sensor_v2_test` | A room server or a sensor. The only new functions there are channel sensing, hop retries, the home repeater, flood resend, and, in the room server, the flood limit |

The files are for the RAK4631 and for devices that are built on it, such as the WisMesh Pocket. GitHub builds them for every change. Open the latest run of [Version 2 prototype](../../../actions/workflows/v2-prototype.yml) and scroll down to *Artifacts*. You have to be signed in to GitHub to download them.

**Frequency.** On a device that has never run MeshCore, these builds start at 917.525 MHz, with a bandwidth of 62.5 kHz, SF7 and CR5. This frequency lies in the 902 to 928 MHz band that is used in North America, away from the usual MeshCore channel there, so that tests don't disturb your local mesh. Outside North America, change the frequency in `variants/rak4631/platformio.ini` and build the firmware again, because a repeater sends an advert as soon as it starts. A device that has already run MeshCore keeps its settings. Set all test devices to the same values.

## Installing from the browser

In Chrome or Edge on a computer, open the [flasher page](https://jasonkresch.github.io/MeshCore/). It installs the same files over USB. It also has a form for setting up a repeater, and a console.

## Installing by hand

1. Screw the antenna on. Transmitting without an antenna can damage the radio.
2. If the device has run MeshCore before and you want to keep its identity, export its private key in the app.
3. Connect the device by USB, and press **Reset** twice quickly. A drive appears, named `RAK4631` or similar. The file `INFO_UF2.TXT` on the drive should say `S140 6.1.1`. If it names another version, stop: these files won't start on that device.
4. If the device has run Meshtastic, erase its storage first. Copy `Flash_erase-nRF32_softdevice_v6.uf2` from the [MeshCore flasher](https://flasher.meshcore.io) to the drive, wait for the restart, and press Reset twice again.
5. Copy the `.uf2` file to the drive. The device restarts by itself.

To go back, do the same with the normal MeshCore or Meshtastic file.

**Companion.** Connect to it in the MeshCore app. The Bluetooth PIN is shown on the screen, or it is 123456. Set a name.

**Repeater.** Use the form on the flasher page. Or open the USB port in a serial terminal at 115200 baud, and enter:

```
set name Test repeater
password <something of your own>
set radio 917.525,62.5,7,5
reboot
```

## What to try

After installing, send a flood advert from every companion, because the advert tells the others that this radio can read version 2. If the app is set to add contacts by hand, add the other test radios, and then let them advertise once more.

**1. Does version 2 start by itself?** Send a message in each direction between two companions with this firmware. Wake the screen of the receiving companion: the sender's name should read, for example, `Alice [v2]`. The app shows the message, and shows "delivered" to the sender, as always.

**2. Old and new firmware together.** Install the normal MeshCore 1.19 on one companion. Messages between it and the others should work in both directions, without `[v2]`.

**3. Through the repeater.** Move two companions so far apart that they only reach each other through the repeater. Repeat test 1 with the new repeater firmware, and, if you have the patience, with the normal firmware. Both should forward version 2 messages.

**4. Weak signal.** At a distance where messages sometimes fail, send 20 messages with `max.resend` at 2 (the installed value). Then send 20 messages with `set max.resend 0` on every device. Compare how many were delivered.

**5. Restart.** Switch both companions off and on, and send again. The name should still show `[v2]`, without new adverts.

**6. Going back to older firmware.** Install the normal firmware on a companion that has already used version 2. Until it sends an advert, the others refuse its messages, and it can't read theirs. After the advert, everything should work in version 1.

**7. A repeater fails.** Put two repeaters between two companions, each within reach of both companions. Send a few messages. Then switch off the repeater that `get maps` or the app shows in the route. The next message should still arrive, a few seconds later than usual. On a repeater that had to send a packet around another one, `get detours` counts it.

**8. Leaving out relays.** This needs three or more repeaters within reach of each other. Enter `set relay.cancel now` on each of them. Wait an hour until all of them have exchanged two maps, or enter `send.map` twice on each of them. Then send group messages. `get relay.cancel` counts the relays that were left out. Every companion should still receive every message, wherever it is. **If one doesn't, that is the most valuable thing you can report.** Please include the answers of `get maps` and `get relay.cancel` from the repeaters around it.

**9. New keys.** After about four messages in each direction, `get v2 <name>` should say `keys renewed: 1 times` on both sides. Restart one side during the renewal, and try again.

**10. Native version 2 packets.** The first flood to a contact is always wrapped in a version 1 packet. After the contact answers, a companion sends the next floods as native version 2 packets, if at least half of the repeaters around both companions have been updated. To cause a flood, reset the path in the app before you send. `get v2.native` counts these floods, and how many of them were confirmed. `get v2 <name>` shows how often this contact gets a native flood.

**11. A repeater with older firmware on the way.** Repeat test 10 with a repeater between the companions that has the normal firmware, if possible version 1.13 or older. Enter `set v2.flood v2` on both companions. The first attempt at a private message is lost at that repeater, and the second attempt should arrive. With `set v2.flood auto`, fewer and fewer first attempts should be native. Messages in a `v2:` channel should all arrive at the first attempt, because they are always wrapped.

**12. Long messages.** Send the longest messages that the app allows, and some with emoji or non-Latin letters.

**13. Flood resend.** Go to a place where the app often says that no repeater has heard your message. Send 20 group messages with `set flood.resend off` on the companion, and 20 with `set flood.resend on`. Compare how many arrive at a second companion beyond the repeater. `get flood.resend` tells you how often a packet was sent again. Right next to the repeater, this should hardly ever happen. If it does, please report it: it means that the companion doesn't hear the repeater well enough, or doesn't wait long enough.

**14. How busy is the channel?** The measured channel use decides how far floods travel, and it has only been tested on a PC. Enter `get flood.auto` on a repeater:

- While nobody sends anything, the value should be close to 0%. **If it is above 5%, please report it,** with the name of the device. It means that the radio mistakes noise for packets.
- While somebody sends one long message after another, the value should be about the fraction of the time during which you hear or see transmissions. It is an average over about a minute.
- If you have a receiver with a waterfall display, compare the two.

**15. The flood limit.** With only a few test devices, the channel never gets busy. To see the limit at work, enter `set flood.busy 10` on all repeaters. You need three or more repeaters in a row, each one out of reach of the repeater after the next one. While the channel is in use more than 30% of the time, the first two repeaters relay a group message, and the third repeater drops it. A flood of a private message still gets through. `get flood.auto` counts the floods that were not relayed. Afterwards, enter `set flood.busy 60` again.

## Moving to the live network

The proposal is meant to work in the existing network, together with radios that have older firmware. So it has to be tested there too, but only after the basic checks have passed on a frequency of your own:

- The test devices don't crash or restart by themselves.
- Messages arrive in tests 1 to 3, 7 and 8.
- `get flood.auto` shows close to 0% on a quiet channel (test 14).
- The test devices send nothing unexpected. For example, a repeater should send a neighbor map only about twice an hour, and a companion should send its notice to a home repeater only about twice a day.

Then move to the live network in steps:

1. **Companions first.** A companion with this firmware changes only its own messages. Set it to the frequency of your local mesh, and use it as you normally would.
2. **One repeater, with the new relay rules turned off.** Ask the owners of the repeaters near yours before you start. Install the repeater firmware, and enter `set relay.cancel off` and `set flood.auto off`. The repeater then relays everything, as repeaters do today.
3. **The same repeater, with the new relay rules turned on.** Enter `set relay.cancel auto` and `set flood.auto on`. Watch whether people near your repeater still receive group messages. Ask them, and compare `get relay.cancel` and `get flood.auto` over a few days.

If anything looks wrong, enter `set relay.cancel off` and `set flood.auto off`, or install the normal firmware again.

## Secure group channels

The name of a channel decides whether it is secure. This works with today's app, because the name travels with the channel's key when you share the channel as a link or QR code.

| The name begins with | What it means |
|---|---|
| `v2:` | The group's messages use version 2: stronger encryption, and protection against replayed messages. Everybody in the channel needs this firmware |
| `v2s:` | In addition, each message is signed by its author. If the signature doesn't match one of your contacts, the name is shown as `A1B2 (unknown)` |

In the app, create a private channel called, for example, `v2:family`, with a random key, and share it with the others. Members with other firmware see nothing in this channel, and what they write in it is not shown. A signed message can have up to 101 characters. Names come from your contacts, so you see `A1B2` instead of a name for somebody whose advert you haven't received.

## Looking inside

These commands show what a companion is doing:

| Command | Answer |
|---|---|
| `get v2` | Whether version 2 is on, how many contacts use version 2, and counts of messages |
| `get v2 Alice` | What the next message to Alice will use, the counters, and how often keys were renewed |
| `set v2 off` | Use version 1 only. Send an advert afterwards |
| `v2.restart Alice` | Start over with Alice, if nothing gets through any more |
| `get v2.native`, `set v2.native off` | Whether private messages may be sent as native version 2 packets, how many repeaters can forward them, and how many native floods were confirmed |
| `get v2.flood`, `set v2.flood v1` | How the first flood of a private message is sent. `auto`: whichever works for this contact. `v1`: always wrapped in version 1, which every repeater forwards. `v2`: always native, which finds better routes, but stops at repeaters with older firmware |
| `get home.repeater`, `set home.repeater off` | Which repeater this radio depends on, and whether to tell that repeater |
| `get flood.resend`, `set flood.resend off` | How often a flood was sent again because no repeater was heard relaying it |

There are two ways to enter these commands on a companion:

- With [meshcore-cli](https://github.com/meshcore-dev/meshcore-cli) on a computer, over Bluetooth or USB. For example: `meshcore-cli cli "get v2"`
- In the console of the flasher page, or in any serial terminal. Restart the companion, and hold its button down within the first 8 seconds, until "CLI Rescue" appears on the USB port (115200 baud). Then type the commands. Restart the companion when you are done.

These commands work on a repeater, in a serial terminal or through remote management:

| Command | Answer |
|---|---|
| `get maps` | The neighbors, how well each one is heard, how well each one hears this repeater, and the number of links in its map |
| `get relay.cancel` | The setting, how many people depend on this repeater, and how many relays were left out |
| `set relay.cancel off` | Relay everything, as repeaters do today |
| `set relay.timing manual` | Use `txdelay` and `rxdelay` again |
| `set maps off` | Send no maps. The repeater then relays everything, and takes no detours |
| `get detours` | How often the repeater sent a packet around a repeater that didn't respond |
| `get flood.auto`, `set flood.auto off` | How much of the time the channel is in use, how many repeaters a group message may have crossed, and how many floods were not relayed |
| `get flood.busy`, `set flood.busy 60` | The channel use, in percent, at which a group message may have crossed 3 repeaters |
| `get flood.resend`, `set flood.resend off` | How often a flood was sent again because no other repeater was heard relaying it |
| `get antenna` | The height and gain that the repeater's adverts state |
| `get v2.native`, `set v2.native off` | How many repeaters can forward native version 2 packets, and whether this one does |

The answer to `get v2` contains these counters:

- `repeats` counts further attempts at a message that had already arrived. These were shown only once.
- `v1 refused` counts version 1 messages in the name of a contact that uses version 2. It should stay at 0, except in test 6, or after somebody removed a contact and added it again.
- `unreadable` counts messages that seemed to be for this radio, but couldn't be opened with any of its keys.
- If the answer says `SELF-TEST FAILED`, the encryption gave a wrong result when the radio started, and version 2 stays off. Please report this.
- `stack` is the least memory that was ever left to the main program. Please report it if it drops below 500.

A message in a chat that begins with `[Notice from your own radio]` comes from your own radio. It tells you that a contact has started over with new keys, or has gone back to older firmware. Apps have no better place for such notices yet.

## Known limits

- Requests, logins, commands and telemetry still use version 1.
- Where there is no repeater, every flood is sent three times. This costs some battery. `set flood.resend off` prevents it.
- The flood limit counts what the radio recognizes as LoRa, and other signals at least 12 dB above the noise. Weak packets that destroy each other are not noticed, so the real channel use can be higher. A repeater with `powersaving` on sleeps between packets, and then counts only the packets that it could decode.
- Keys are renewed for up to 32 contacts. For any other contacts, the long-term keys stay in use.
- Erased keys may remain in flash storage until its pages are used again.
- After a contact has been removed and added again, old messages from that contact that somebody recorded could be shown once more.
- If the storage is erased and the identity restored, the clock must be right before the first message is sent. The app sets the clock when it connects.
- Anybody can write the IDs of repeaters into the path of a packet. Somebody close to a repeater, with a signal as strong as one of its neighbors, can make it believe that a packet has already been relayed. The repeater may then leave out its own relay. This needs a transmitter on the spot, and `set relay.cancel off` prevents it.
- Repeaters recognize a native version 2 packet by its last 8 bytes, and they can't check whether the packet is genuine. Somebody who quickly sends a fake copy with the same last 8 bytes can make repeaters drop the real packet. The next attempt has different last bytes. Wrapped messages are not affected.
- A radio identifies the repeaters on a route by 2-byte IDs. A route that was found by a wrapped flood has 1-byte IDs, which is the default, so messages on it are wrapped. A route that was found by a native flood has 2-byte IDs.
- If the same identity is used on two radios, both radios need this firmware. Otherwise, the version 1 messages of the radio with older firmware are refused.
- The marker byte (`F2`), the advert bits and the control packets (`A0`, `B0`) haven't been agreed with the MeshCore developers, and they may change. Then all test devices need the new firmware.

## How it was tested so far

- [`test/v2_network`](../test/v2_network) runs the real message code of this branch, of version 1.19.0, and of version 1.13.0 on one simulated radio network. It covers:
  - every combination of old and new firmware,
  - lost frames, and restarts at every point of a key renewal,
  - failing or lost storage,
  - changed, forged and repeated frames,
  - repeaters that fail, and people who move,
  - repeaters with older firmware that a sender doesn't know about,
  - how senders learn whether native floods get through,
  - floods that are lost at their start, and
  - how far each kind of flood travels on channels that are between 0% and 80% full.
- [`test/v2_crypto`](../test/v2_crypto) checks the cryptography against published test vectors.
- [`test/v2_storage`](../test/v2_storage) cuts the power at every step of saving.
- [`test/flasher`](../test/flasher) compares the web flasher with Adafruit's own tool.

None of these tests says anything about timing on the air, range, or behavior on a busy channel.

This guide and the prototype were written with Claude, an AI model made by Anthropic.
