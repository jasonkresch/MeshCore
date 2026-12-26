"""Usage: page_test.py <assembled site> [folder for screenshots]     Uses the page in Chromium with a pretend RAK4631. Needs playwright."""
import functools, hashlib, http.server, pathlib, sys, threading

from playwright.sync_api import sync_playwright

site, shots = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else None
mock = (pathlib.Path(__file__).parent / "mock_serial.js").read_text()
failures = 0


def check(ok, what, detail=""):
    global failures
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}{'' if ok else '   got: ' + str(detail)}")
    failures += not ok


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args): pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(site)))
threading.Thread(target=server.serve_forever, daemon=True).start()

with sync_playwright() as p:
    browser = p.chromium.launch()

    def open_page(width=1280, height=1000, script=mock):
        page = browser.new_page(viewport=dict(width=width, height=height))
        page.errors = []
        page.on("pageerror", lambda e: page.errors.append(str(e)))
        page.on("console", lambda m: page.errors.append(m.text) if m.type == "error" else None)
        page.add_init_script(script)
        page.goto(f"http://localhost:{server.server_port}/")
        page.wait_for_selector("#builds label")
        return page

    def shot(page, name):
        if shots: page.screenshot(path=shots / f"{name}.png", full_page=True)

    def until(page, text, ms=60000):
        page.wait_for_function("t => document.querySelector('#status').textContent.includes(t)", arg=text, timeout=ms)

    status = lambda page: page.inner_text("#status")

    page = open_page()
    shot(page, "start")
    page.click("#builds label:nth-child(2)")
    check(page.inner_text("#flash") == "Flash repeater", "the button names what it installs")
    page.click("#flash")
    until(page, "once more")
    check(page.inner_text("#flash") == "Choose it again", "a device with running firmware is restarted, then chosen again")
    page.click("#flash")
    page.wait_for_function("/page [6-9]\\d of/.test(document.querySelector('#status').textContent)")
    shot(page, "flashing")
    until(page, "Done")
    got = page.evaluate("async () => [...new Uint8Array(await crypto.subtle.digest('SHA-256', Uint8Array.from(dev.image)))].map(b => b.toString(16).padStart(2, '0')).join('')")
    image = (site / "firmware/RAK_4631_repeater_v2_test/app.bin").read_bytes()
    check(got == hashlib.sha256(image).hexdigest(), "the device got the repeater firmware, unchanged")
    check(page.get_attribute("#fall", "aria-valuenow") == "100", "progress shows 100")

    page.fill("[name=name]", "Hilltop")
    page.fill("[name=password]", "secret")
    page.click("#setup-repeater button")
    page.wait_for_function("document.querySelector('#log').textContent.includes('disconnected')")
    sent = page.evaluate("dev.log")
    check(sent[0].startswith("time ") and sent[1:] == ["set name Hilltop", "password secret", "set radio 917.525,62.5,7,5", "reboot"], "sets up a repeater", sent)
    check("secret" not in page.inner_text("#log"), "keeps the password out of the console")
    shot(page, "set-up")
    check(not page.errors, "no script errors", page.errors)

    page = open_page()
    page.evaluate("dev.mode = 'boot'; dev.stopAt = 20000")
    page.click("#flash")
    until(page, "disconnected")
    check("Press Reset twice" in status(page) and not page.is_disabled("#flash"), "unplugged half way: says so, and can be tried again", status(page))
    page.evaluate("dev.stopAt = 1e9; dev.image = []; dev.expects = 1")
    page.click("#flash")
    until(page, "Done")
    check(True, "the second try works")
    page.evaluate("dev.stuck = true; dev.image = []; dev.mode = 'boot'; dev.expects = 1")
    page.click("#flash")
    until(page, "has not restarted")
    check(page.eval_on_selector("#status", "e => e.classList.contains('bad')"), "does not say it is done when the device does not restart")
    page.evaluate("dev.refuse = true")
    page.click("#flash")
    until(page, "No device chosen")
    check(not page.eval_on_selector("#status", "e => e.classList.contains('bad')"), "closing the browser's list is not an error")

    page = open_page(390, 844, "Object.defineProperty(navigator, 'serial', { value: undefined })")
    shot(page, "phone")
    check(page.is_visible("#unsupported") and page.is_disabled("#flash"), "a browser without Web Serial is told so")
    check(page.evaluate("document.documentElement.scrollWidth <= innerWidth"), "fits a phone")
    browser.close()

print("%d FAILED" % failures if failures else "all passed")
sys.exit(failures > 0)
