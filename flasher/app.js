import { install, AckReader, DfuError, PAGE } from "./dfu.js";

const $ = selector => document.querySelector(selector);
const sleep = ms => new Promise(done => setTimeout(done, ms));
const RAK = { usbVendorId: 0x239a };          // Adafruit's number, which RAK's bootloader and MeshCore's firmware both use

let builds = [], chosen = null, busy = false;

// ---------------------------------------------------------------- The waterfall

// A LoRa packet begins with 8 plain upward chirps and 2 downward ones. Then come the symbols: upward chirps that start at another
// frequency and wrap around at the edge of the band. The first part lights up while the device erases, then one symbol per page.
const fall = {
  box: $("#fall"), canvas: $("#fall canvas"), symbols: [], lit: 0, pages: 0,
  LEAD: 10,

  prepare(image) {
    this.pages = Math.ceil(image.length / PAGE);
    this.symbols = [];
    for (let at = 0; at < image.length; at += PAGE) {
      let sum = 0;
      for (const b of image.subarray(at, at + PAGE)) sum = sum * 31 + b >>> 0;
      this.symbols.push(sum % 128 / 128);
    }
    this.show(0);
  },
  show(lit) {
    this.lit = lit;
    const written = Math.max(0, lit - this.LEAD);
    this.box.setAttribute("aria-valuenow", this.pages ? Math.round(100 * written / this.pages) : 0);
    this.draw();
  },
  draw() {
    const scale = window.devicePixelRatio || 1, width = this.box.clientWidth, total = this.LEAD + (this.pages || 134);
    const perRow = Math.ceil(total / Math.ceil(total * 13 / width)), step = width / perRow, rows = Math.ceil(total / perRow);
    const high = Math.min(92, 300 / rows), gap = 14, height = rows * high + (rows + 1) * gap;
    this.canvas.width = width * scale;
    this.canvas.height = height * scale;
    this.canvas.style.height = height + "px";
    const g = this.canvas.getContext("2d");
    g.scale(scale, scale);

    let seed = 7;                                       // the same noise every time, so that nothing flickers
    const random = () => (seed = seed * 16807 % 2147483647) / 2147483647;
    for (let i = 0; i < width * height / 55; i++) {
      g.fillStyle = random() < .15 ? "#2f5fc4" : "#17327e";
      g.fillRect(random() * width, random() * height, 1.6, 1.2);
    }

    g.lineCap = "butt";
    for (let i = 0; i < total; i++) {
      const x = (i % perRow) * step, y = gap + Math.floor(i / perRow) * (high + gap), on = i < this.lit;
      const line = (t0, f0, t1, f1) => { g.moveTo(x + t0 * step, y + (1 - f0) * high); g.lineTo(x + t1 * step, y + (1 - f1) * high); };
      g.strokeStyle = on ? "#ffd92e" : "#2b4c9e";
      g.lineWidth = on ? 2.4 : 1;
      g.beginPath();
      if (i < 8) line(0, 0, 1, 1);
      else if (i < this.LEAD) line(0, 1, 1, 0);
      else {
        const start = this.symbols[i - this.LEAD];
        if (start === undefined) line(0, 0, 1, 0);      // nothing chosen yet
        else { line(0, start, 1 - start, 1); line(1 - start, 0, 1, start); }
      }
      g.stroke();
    }
  },
};
new ResizeObserver(() => fall.draw()).observe(fall.box);

// ---------------------------------------------------------------- Serial port

/** An open port that hands out what it receives. */
class Link {
  constructor(port, onData) { this.port = port; this.onData = onData; this.gone = new Promise(done => { this.end = done; }); }

  async open() {
    for (let attempt = 0; ; attempt++) {
      try { await this.port.open({ baudRate: 115200, bufferSize: 8192 }); break; } catch (error) {
        if (attempt === 4) throw new DfuError("The port is in use. Close other programs or tabs that use the device, then try again.");
        await sleep(400);                               // it may still be starting up
      }
    }
    await this.port.setSignals({ dataTerminalReady: true }).catch(() => {});
    this.writer = this.port.writable.getWriter();
    this.reader = this.port.readable.getReader();
    this.reading = (async () => {
      try {
        for (;;) {
          const { value, done } = await this.reader.read();
          if (done) break;
          this.onData(value);
        }
      } catch { /* unplugged or restarted */ }
      this.end();
    })();
  }
  async write(bytes) {
    try { await this.writer.write(bytes); } catch { throw new DfuError("The device was disconnected."); }
  }
  async close() {
    try { await this.reader.cancel(); } catch {}
    await this.reading;
    try { this.reader.releaseLock(); this.writer.releaseLock(); } catch {}
    try { await this.port.close(); } catch {}
  }
}

async function choosePort() {
  try { return await navigator.serial.requestPort({ filters: [RAK] }); } catch { return null; }     // closed the list
}

// ---------------------------------------------------------------- Flashing

function say(text, bad = false) {
  $("#status").textContent = text;
  $("#status").classList.toggle("bad", bad);
}

async function load(build) {
  const get = async name => {
    const answer = await fetch(`firmware/${build.id}/${name}`);
    if (!answer.ok) throw new DfuError("The firmware could not be downloaded. Reload the page and try again.");
    return new Uint8Array(await answer.arrayBuffer());
  };
  const [image, init] = await Promise.all([get("app.bin"), get("app.dat")]);
  const hash = [...new Uint8Array(await crypto.subtle.digest("SHA-256", image))].map(b => b.toString(16).padStart(2, "0")).join("");
  if (hash !== build.sha256) throw new DfuError("The download is damaged. Reload the page and try again.");
  return { image, init };
}

const inBootloader = port => !(port.getInfo().usbProductId & 0x8000);      // 0x0029 there, 0x8029 when the firmware runs

/** Opening the port at 1200 baud and closing it again tells the firmware to restart into its bootloader. */
async function restartIntoBootloader(port) {
  try { await port.open({ baudRate: 1200 }); } catch {
    throw new DfuError("The port is in use. Close other programs or tabs that use the device, then try again.");
  }
  await sleep(100);
  await port.setSignals({ dataTerminalReady: false }).catch(() => {});
  await port.close().catch(() => {});
  await sleep(1500);
}

async function flash() {
  await closeConsole();
  const port = await choosePort();
  if (!port) return say("No device chosen. If yours was not in the list, see below.");
  busy = true;
  refresh();
  let link;
  try {
    if (!inBootloader(port)) {
      say("Restarting the device…");
      await restartIntoBootloader(port);
      again = true;                                     // it comes back as another USB device, which the browser asks about again
      return say("It restarted and is ready. Press the button and choose it once more.");
    }
    again = false;
    refresh();
    say("Downloading the firmware…");
    const { image, init } = await load(chosen);
    fall.prepare(image);

    let answers = [], waiting = null;
    const reader = new AckReader();
    link = new Link(port, chunk => {
      for (const b of chunk) {
        const number = reader.push([b]);
        if (number !== null) { answers.push(number); waiting?.(); }
      }
    });
    say("Connecting…");
    await link.open();
    await sleep(100);

    // The lead-in of the waterfall fills while the flash is erased, whose length is only known roughly
    const pages = fall.pages, eraseMs = Math.max(500, (pages + 1) * 89.7);
    let lead = 0;
    const ticking = setInterval(() => { if (lead < fall.LEAD) fall.show(++lead); }, eraseMs / fall.LEAD);
    say("Clearing the old firmware. Don't unplug it now.");
    try {
      await install({
        write: bytes => link.write(bytes),
        flush: () => { answers = []; },
        ack: ms => new Promise((done, fail) => {
          const settle = () => { clearTimeout(timer); waiting = null; done(answers.length ? answers.shift() : null); };
          const timer = setTimeout(settle, ms);
          waiting = settle;
          link.gone.then(() => { clearTimeout(timer); fail(new DfuError("The device was disconnected.")); });
          if (answers.length) settle();
        }),
        sleep,
      }, image, init, (done, total) => {
        clearInterval(ticking);
        fall.show(fall.LEAD + done);
        say(`Writing page ${done} of ${total}. Don't unplug it now.`);
      });
    } finally { clearInterval(ticking); }

    say("Written. The device is installing it, which can take half a minute. Don't unplug it yet.");
    const restarted = await Promise.race([link.gone.then(() => true), sleep(40000)]);      // it drops off USB when it restarts
    if (restarted) say(`Done. The device restarts as a ${chosen.role}. Now set it up below.`);
    else say("Everything was sent, but the device has not restarted. Press Reset once. If it does not start, its bootloader refused the firmware: see the test guide, under Installing by hand.", true);
  } catch (error) {
    if (!(error instanceof DfuError)) console.error(error);
    say(`${error instanceof DfuError ? error.message : "Something went wrong: " + error.message} Press Reset twice on the device, then flash again.`, true);
  } finally {
    await link?.close();
    busy = false;
    refresh();
  }
}
let again = false;

// ---------------------------------------------------------------- Console and setup

let session = null;
const log = $("#log");

function print(text) {
  const atEnd = log.scrollTop + log.clientHeight > log.scrollHeight - 30;
  log.textContent = (log.textContent + text.replace(/\r/g, "")).slice(-40000);
  if (atEnd) log.scrollTop = log.scrollHeight;
}

async function openConsole() {
  if (session) return true;
  const port = await choosePort();
  if (!port) return false;
  const decoder = new TextDecoder();
  const link = new Link(port, chunk => {
    const text = decoder.decode(chunk, { stream: true });
    link.heard = (link.heard ?? "") + text;
    if (!link.quiet) print(text);
  });
  log.hidden = $("#command").hidden = false;
  try { await link.open(); } catch (error) { print(error.message + "\n"); return false; }
  session = link;
  print("Console open.\n");
  link.gone.then(async () => { if (session === link) { session = null; await link.close(); print("\nThe device was disconnected.\n"); refresh(); } });
  refresh();
  return true;
}

async function closeConsole() {
  const link = session;
  session = null;
  if (link) { await link.close(); print("\nConsole closed.\n"); }
  refresh();
}

const type = line => session?.write(new TextEncoder().encode(line + "\r"));

/** Sends a command and waits for the line with its answer. */
async function ask(line) {
  if (!session) return null;
  session.heard = "";
  await type(line);
  for (let i = 0; i < 40; i++) {
    const answer = session?.heard.match(/-> (.*)\r?\n/);
    if (answer) return answer[1].trim();
    await sleep(100);
  }
  return null;
}

async function setUpRepeater(event) {
  event.preventDefault();
  const v = Object.fromEntries(new FormData(event.target));
  if (!await openConsole()) return;
  const button = event.target.querySelector("button");
  button.disabled = true;
  const commands = [`time ${Math.floor(Date.now() / 1000)}`, `set name ${v.name}`, `password ${v.password}`, `set radio ${v.freq},${v.bw},${v.sf},${v.cr}`];
  let silent = 0, refused = false;
  for (const command of commands) {
    const secret = command.startsWith("password");       // the device repeats it, so don't show that
    if (session) session.quiet = secret;
    const answer = await ask(command);
    if (secret) { if (session) session.quiet = false; print(`password (not shown)\n${answer === null ? "" : "  -> " + answer.replace(v.password, "(not shown)") + "\n"}`); }
    if (answer === null) silent++;
    else if (/^err/i.test(answer) && !command.startsWith("time")) refused = true;
  }
  if (silent === commands.length) print("\nNo answer. Is this device a repeater, and has it finished starting? Try again.\n");
  else if (refused || silent) print("\nThe repeater did not accept everything. See its answers above, correct the values and save again.\n");
  else { print("\nSaved. Restarting the repeater so that it uses the new settings.\n"); await type("reboot"); }
  button.disabled = false;
}

// ---------------------------------------------------------------- Page

function refresh() {
  const button = $("#flash");
  button.disabled = busy || !chosen || !navigator.serial;
  $("#setup-repeater button").disabled = busy || !navigator.serial;
  if (chosen) button.textContent = again ? "Choose it again" : `Flash ${chosen.role}`;
  document.querySelectorAll("#builds input, #connect").forEach(e => { e.disabled = busy; });
  $("#connect").textContent = session ? "Close console" : "Open console";
  document.querySelectorAll("#shortcuts button").forEach(e => { e.hidden = !session; });
}

function choose(build) {
  chosen = build;
  const repeater = build.role === "repeater";
  $("#setup-repeater").hidden = !repeater;
  $("#setup-companion").hidden = repeater;
  document.querySelectorAll("a.uf2").forEach(a => { a.href = `firmware/${build.id}/${build.uf2}`; a.download = build.uf2; });
  $("#shortcuts").replaceChildren(...(repeater ? ["ver", "neighbors", "get radio", "advert"] : ["ver", "get v2", "get radio", "get max.resend"]).map(text => {
    const b = document.createElement("button");
    b.type = "button";
    b.textContent = text;
    b.onclick = () => type(text);
    return b;
  }));
  refresh();
}

async function start() {
  if (!navigator.serial) {
    $("#unsupported").hidden = false;
    $("#fall").hidden = $("#fall + p").hidden = $("#console").hidden = true;
    say("Needs Chrome or Edge on a computer.");
  }
  let list;
  try {
    list = await (await fetch("firmware/builds.json", { cache: "no-cache" })).json();
  } catch { return say("The list of firmware could not be loaded. Reload the page.", true); }
  builds = list.builds;
  $("#version").textContent = `Built ${new Date(list.built).toLocaleString(undefined, { dateStyle: "long", timeStyle: "short" })} from commit ${list.commit.slice(0, 8)}.`;
  $("#builds").replaceChildren(...builds.map((build, i) => {
    const label = document.createElement("label"), input = document.createElement("input"), name = document.createElement("b"), about = document.createElement("span");
    Object.assign(input, { type: "radio", name: "build", value: build.id, checked: i === 0 });
    input.onchange = () => { choose(build); if (navigator.serial) say("Ready."); };
    name.textContent = build.name;
    about.textContent = build.about;
    label.append(input, name, about);
    return label;
  }));
  choose(builds[0]);
  if (navigator.serial) say("Ready.");
}

$("#flash").onclick = flash;
$("#connect").onclick = () => session ? closeConsole() : openConsole();
$("#setup-repeater").onsubmit = setUpRepeater;
$("#command").onsubmit = event => { event.preventDefault(); const line = $("#line"); if (line.value) type(line.value); line.value = ""; };
window.addEventListener("beforeunload", event => { if (busy) event.preventDefault(); });
start();
