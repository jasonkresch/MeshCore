// Usage: node test.mjs <app.bin> <app.dat> <bytes that adafruit-nrfutil sent for them>
import { readFileSync } from "node:fs";
import { install, packet, AckReader, DfuError, PAGE } from "../../flasher/dfu.js";

const [image, init, expected] = process.argv.slice(2).map(f => new Uint8Array(readFileSync(f)));
let failures = 0;
const check = (ok, what) => { console.log(`  ${ok ? "ok  " : "FAIL"}  ${what}`); if (!ok) failures++; };

const same = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);
const unslip = bytes => {
  const out = [];
  for (let i = 0; i < bytes.length; i++) out.push(bytes[i] !== 0xdb ? bytes[i] : bytes[++i] === 0xdc ? 0xc0 : 0xdb);
  return out;
};

// A bootloader as far as this protocol goes. 'trouble' may lose or damage a packet or its answer.
class Bootloader {
  expects = 1; image = []; started = null; init = null; stopped = false; sent = []; answers = [];
  constructor(trouble = () => null) { this.trouble = trouble; }
  async write(bytes) {
    this.sent.push(...bytes);
    const what = this.trouble();
    if (what === "lost") return;
    const p = unslip(bytes.slice(1, -1));
    if (what === "damaged") p[Math.floor(p.length / 2)] ^= 1;
    const length = p[1] >> 4 | p[2] << 4;
    const intact = (p[0] + p[1] + p[2] + p[3] & 0xff) === 0 && p.length === 6 + length
      && same(packet(p[0] & 7, p.slice(4, -2)), bytes);
    if (intact && (p[0] & 7) === this.expects) {
      this.expects = (this.expects + 1) % 8;
      const type = p[4], body = p.slice(8, -2);
      if (type === 3) this.started = body;
      if (type === 1) this.init = body.slice(0, -2);
      if (type === 4) this.image.push(...body);
      if (type === 5) this.stopped = true;
    }
    if (what === "answer lost") return;
    const head = [this.expects << 3, 0, 0];
    this.answers.push(...[0xc0, ...head, -head[0] & 0xff, 0xc0]);
  }
  async ack() {
    const reader = new AckReader();
    while (this.answers.length) {                       // in pieces, as a serial port gives them
      const number = reader.push(this.answers.splice(0, 1));
      if (number !== null) return number;
    }
    return null;
  }
  flush() { this.answers = []; }
  async sleep() {}
}

{
  const device = new Bootloader();
  const pages = [];
  await install(device, image, init, (done, total) => pages.push([done, total]));
  check(same(device.sent, expected), `sends the same ${expected.length} bytes as adafruit-nrfutil`);
  check(same(device.image, image) && same(device.init, init) && device.stopped, "the device gets the whole image");
  const total = Math.ceil(image.length / PAGE);
  check(pages.length === total && pages.every(([d, t], i) => d === i + 1 && t === total), `reports each of ${total} pages once`);
}
{
  let n = 0;
  const kinds = ["lost", "damaged", "answer lost"];
  const device = new Bootloader(() => ++n % 5 === 0 ? kinds[n / 5 % 3] : null);
  await install(device, image, init);
  check(same(device.image, image) && device.stopped, "one packet in five lost or damaged: still exact");
}
{
  let n = 0, error;
  const device = new Bootloader(() => ++n > 20 ? "lost" : null);
  try { await install(device, image, init); } catch (e) { error = e; }
  check(error instanceof DfuError && !device.stopped, "unplugged: stops with an error, never says it is done");
}
console.log(failures ? "FAILED" : "all passed");
process.exit(failures ? 1 : 0);
