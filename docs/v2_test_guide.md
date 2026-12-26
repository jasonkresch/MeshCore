# Testing the version 2 prototype

This branch is an experiment for the [MeshCore version 2 proposal](https://github.com/jasonkresch/meshcore-v2-proposal). It is not a MeshCore release. Please don't report problems with it to the MeshCore developers.

> **Do not rely on the encryption yet.** Nobody has reviewed it, and it has been tested on a PC much more than on radios.

> **Do not put the repeater build on a network that people use.** Simulations of [networks shaped like real ones](https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/real-networks.md) show that a well-connected repeater with this build leaves out relays that small repeaters around it need, and that it waits too long. `set relay.cancel off` prevents the first, but not the second. The rule will be replaced. On a separate frequency, with a few radios of your own, neither matters.

What it adds to MeshCore 1.19 (`dev` of 26 December 2026):

| | Where | What you should notice |
|---|---|---|
| Private messages in version 2 | companions | `[v2]` beside the sender's name on the screen, once both sides have this firmware |
| Retry at each hop ([MeshCore PR #2670](https://github.com/meshcore-dev/MeshCore/pull/2670) by Florian Sager) | both | fewer messages that need the app to try again |
| Less needless relaying | repeater | nothing on a small network: it starts with 6 neighbouring repeaters |
| Private messages before group messages when it is busy | repeater | only on a busy channel |

Group messages, room servers, repeater logins, commands, telemetry and adverts still work as in version 1. The phone app needs no change.

## The files

| File name starts with | For |
|---|---|
| `RAK_4631_companion_radio_ble_v2_test` | a node that you use with the phone app over Bluetooth |
| `RAK_4631_companion_radio_usb_v2_test` | the same over USB, for a computer |
| `RAK_4631_repeater_v2_test` | a repeater |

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

**7. Long messages.** The longest the app allows, and some with emoji or non-Latin letters.

## Looking inside

These commands show what a companion is doing:

| Command | Answer |
|---|---|
| `get v2` | on or off, how many contacts get version 2, and counts of messages |
| `get v2 Alice` | what the next message to Alice will use, and the counters |
| `set v2 off` | use version 1 only. Send an advert afterwards |

There are two ways to enter them:

- With [meshcore-cli](https://github.com/meshcore-dev/meshcore-cli) on a computer, over Bluetooth or USB: `meshcore-cli cli "get v2"`
- In the console of the flasher page, or any serial terminal: restart the companion, hold its button down within the first 8 seconds until "CLI Rescue" appears on the USB port (115200 baud), then type. Restart it when done.

In the answer to `get v2`, `repeats` counts further attempts at a message that had already arrived, which were shown only once. `v1 refused` counts version 1 messages in the name of a contact that uses version 2; it should stay 0 except in test 6, or after somebody removed a contact and added it again. If it says `SELF-TEST FAILED`, the encryption gave a wrong result at start and version 2 stays off: please report that. `stack` is the least memory that was ever left to the main program. Please report it if it drops below 500.

## Known limits

- Only private messages between companions use version 2. The route to a contact is still also learned from version 1 packets.
- After removing a contact and adding it again, old messages from that contact, recorded by someone, could be shown once more. The same holds if the storage is erased.
- If the storage is erased and the identity restored, the clock must be right before the first message is sent. The app sets it on connecting. If a contact still does not get your messages afterwards, it should remove you and add you again.
- The marker byte (`F2`) and the advert bits are not agreed with the MeshCore developers and may change. Then all test devices need the new firmware.

## How it was tested so far

[`test/v2_network`](../test/v2_network) runs the real message code of this branch and of version 1.19.0 on one simulated radio network: every combination of old and new, one frame in three lost, restarts, failing storage, changed and repeated frames, and going back. [`test/v2_crypto`](../test/v2_crypto) checks the cryptography against published test vectors. [`test/v2_storage`](../test/v2_storage) cuts the power at every step of saving. [`test/flasher`](../test/flasher) compares the web flasher with Adafruit's own tool. None of them says anything about timing on the air, range, or how it does on a busy channel.

Written with Claude (Anthropic).
