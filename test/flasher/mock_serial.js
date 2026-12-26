// Web Serial with one pretend RAK4631, which runs either a repeater or its bootloader. Makes time pass faster.
(() => {
  const realTimeout = window.setTimeout; const SPEED = window.__speed || 60;
  window.setTimeout = (f, ms, ...a) => realTimeout(f, (ms||0)/SPEED, ...a);
  const realInterval = window.setInterval; window.setInterval = (f, ms, ...a) => realInterval(f, Math.max(4, ms/SPEED), ...a);
  const dev = window.dev = { mode: "app", image: [], log: [], expects: 1, fail: 0, prompts: 0, cli: "" , stopAt: 1e9};
  let current = null;
  const drop = () => { const p = current; current = null; p?._die(); };
  class Port {
    constructor() { this.boot = dev.mode === "boot"; }
    getInfo() { return { usbVendorId: 0x239a, usbProductId: this.boot ? 0x0029 : 0x8029 }; }
    async open({ baudRate }) {
      if (this.isOpen) throw new Error("already open");
      this.isOpen = true; this.baud = baudRate; current = this;
      this.readable = new ReadableStream({ start: c => { this.c = c; } });
      this.writable = new WritableStream({ write: b => { if (this.dead) throw new Error("lost"); this.boot ? this.dfu(b) : this.shell(b); } });
    }
    async setSignals() {}
    async close() { if (this.readable?.locked || this.writable?.locked) throw new Error("locked"); this.isOpen = false; if (!this.boot && this.baud === 1200) { dev.mode = "boot"; dev.expects = 1; } }
    _die() { this.dead = true; try { this.c.error(new Error("lost")); } catch {} }
    dfu(bytes) {
      const f = []; for (let i = 1; i < bytes.length - 1; i++) f.push(bytes[i] !== 0xdb ? bytes[i] : bytes[++i] === 0xdc ? 0xc0 : 0xdb);
      if ((f[0] & 7) === dev.expects) {
        dev.expects = (dev.expects + 1) % 8;
        if (f[4] === 4) for (const b of f.slice(8, -2)) dev.image.push(b);
        if (f[4] === 5 && !dev.stuck) realTimeout(() => { dev.mode = "app"; drop(); }, 80);
      }
      if (dev.image.length > dev.stopAt) { drop(); return; }
      const h = dev.expects << 3; const a = [0xc0, h, 0, 0, -h & 0xff, 0xc0];
      this.c.enqueue(new Uint8Array(a.slice(0, 2))); this.c.enqueue(new Uint8Array(a.slice(2)));
    }
    shell(bytes) {
      const t = new TextDecoder().decode(bytes); dev.cli += t; let out = t;
      if (t.endsWith("\r")) {
        const line = dev.cli.trim(); dev.cli = ""; dev.log.push(line);
        const r = line.startsWith("time") ? "OK - clock set: 16:20 - 26/12/2026 UTC" : line.startsWith("password") ? "password now: " + line.slice(9) : line.startsWith("set radio") ? "OK - reboot to apply" : line === "ver" ? "v1.19.0-v2test1 (Build: 26-Dec-2026)" : line === "reboot" ? "" : "OK";
        out += "\n" + (r ? "  -> " + r + "\r\n" : "");
        if (line === "reboot") realTimeout(drop, 30);
      }
      this.c.enqueue(new TextEncoder().encode(out));
    }
  }
  const serial = { async requestPort() { dev.prompts++; if (dev.refuse) throw new DOMException("no", "NotFoundError"); return new Port(); }, addEventListener() {} };
  Object.defineProperty(navigator, "serial", { value: serial });
})();
