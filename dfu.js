// Installs an application through the serial bootloader of nRF52 boards (Adafruit's bootloader, as on the RAK4631).
//
// The protocol is Nordic's old serial DFU: numbered packets, each with a header, a CRC and SLIP framing, and an acknowledgement for
// every one. This follows adafruit-nrfutil, and test/flasher compares the two byte for byte. No DOM and no Web Serial in here, so
// that it can be tested without a browser.

export const PAGE = 4096;                 // the flash is erased and written in pages of this size
const CHUNK = 512;                        // firmware bytes per packet
const START = 3, INIT = 1, DATA = 4, STOP = 5;
const APPLICATION = 4;                    // what is being replaced: only the application, never the bootloader or the radio stack
const ERASE_MS = 89.7, WRITE_MS = 102.4;  // longest times per page

function crc16(bytes) {
  let crc = 0xffff;
  for (const b of bytes) {
    crc = (crc >> 8 & 0xff) | (crc << 8 & 0xff00);
    crc ^= b;
    crc ^= (crc & 0xff) >> 4;
    crc ^= crc << 12 & 0xffff;
    crc ^= (crc & 0xff) << 5 & 0xffff;
  }
  return crc & 0xffff;
}

const words = (...values) => values.flatMap(v => [v & 0xff, v >>> 8 & 0xff, v >>> 16 & 0xff, v >>> 24 & 0xff]);

/** One packet as it goes over the wire. 'sequence' runs from 0 to 7. */
export function packet(sequence, body) {
  const head = [
    sequence | (sequence + 1) % 8 << 3 | 1 << 6 | 1 << 7,      // number, number expected back, has a CRC, wants an answer
    14 | (body.length & 0x0f) << 4,
    body.length >> 4 & 0xff,
  ];
  head.push(-(head[0] + head[1] + head[2]) & 0xff);
  const plain = [...head, ...body];
  const crc = crc16(plain);
  const out = [0xc0];
  for (const b of [...plain, crc & 0xff, crc >> 8]) {
    if (b === 0xc0) out.push(0xdb, 0xdc);
    else if (b === 0xdb) out.push(0xdb, 0xdd);
    else out.push(b);
  }
  out.push(0xc0);
  return Uint8Array.from(out);
}

/** Collects received bytes and returns the packet number that the bootloader expects next, once an answer is complete. */
export class AckReader {
  #bytes = [];
  push(chunk) {
    for (const b of chunk) {
      if (b !== 0xc0) { this.#bytes.push(b); continue; }
      const got = this.#bytes;
      this.#bytes = [];
      if (got.length === 0) continue;                      // the first of the two marks around an answer
      const first = got[0] === 0xdb ? (got[1] === 0xdc ? 0xc0 : 0xdb) : got[0];
      return first >> 3 & 7;
    }
    return null;
  }
}

export class DfuError extends Error {}

/**
 * port.write(bytes)      sends, resolves when handed over
 * port.ack(ms)           resolves with the number from AckReader, or null when nothing came in time
 * port.flush()           forgets answers that came too late
 * port.sleep(ms)
 * onPage(done, total)    called after each written flash page
 */
export async function install(port, image, initPacket, onPage = () => {}) {
  let sequence = 0;
  const send = async (body, wait) => {
    sequence = (sequence + 1) % 8;
    const bytes = packet(sequence, body);
    for (let attempt = 0; attempt < 3; attempt++) {
      port.flush();
      await port.write(bytes);
      const ack = await port.ack(wait);
      if (ack === (sequence + 1) % 8) return;
      // Anything else means that this packet was damaged on the way, so it goes out again. A bootloader that did get it, but whose
      // answer was lost, recognises the number and only answers.
    }
    throw new DfuError("The device stopped answering.");
  };

  const pages = Math.ceil(image.length / PAGE);
  await send(words(START, APPLICATION, 0, 0, image.length), 3000);
  await port.sleep(Math.max(500, (Math.floor(image.length / PAGE) + 1) * ERASE_MS));     // it erases the flash now, and is deaf
  await send([...words(INIT), ...initPacket, 0, 0], 3000);

  for (let at = 0, n = 0; at < image.length; at += CHUNK, n++) {
    await send([...words(DATA), ...image.subarray(at, at + CHUNK)], 3000);
    if (n % 8 === 0) await port.sleep(WRITE_MS);
    const done = Math.min(at + CHUNK, image.length);
    if (done % PAGE === 0 || done === image.length) onPage(Math.ceil(done / PAGE), pages);
  }
  await port.sleep(WRITE_MS);
  await send(words(STOP), 3000);
}
