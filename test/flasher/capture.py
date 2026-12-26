"""Runs adafruit-nrfutil against a pretend device, and saves what it sends."""
import os, pty, sys, threading, time, tty

import serial
from nordicsemi.dfu.dfu import Dfu
from nordicsemi.dfu.dfu_transport_serial import DfuTransportSerial

serial.Serial.setDTR = lambda self, on=True: None      # a pseudo-terminal has no such line

package, out = sys.argv[1:]
master, slave = pty.openpty()
tty.setraw(slave)
got = bytearray()


def device():
    frame = bytearray()
    while True:
        try:
            data = os.read(master, 4096)
        except OSError:
            return
        got.extend(data)
        for b in data:
            if b == 0xC0 and frame:
                n = (frame[0] >> 3) & 7
                head = [n << 3, 0, 0]
                body = bytes(head + [-sum(head) & 0xFF]).replace(b"\xdb", b"\xdb\xdd").replace(b"\xc0", b"\xdb\xdc")
                os.write(master, b"\xc0" + body + b"\xc0")
                frame.clear()
            elif b != 0xC0:
                frame.append(b)


threading.Thread(target=device, daemon=True).start()
Dfu(package, DfuTransportSerial(os.ttyname(slave), 115200)).dfu_send_images()
time.sleep(0.3)
open(out, "wb").write(got)
