#!/usr/bin/env python3
"""Usage: assemble.py <folder with the built .zip and .uf2 files> <output folder> <commit>
Puts the page and the firmware together into a folder that any web server can serve."""
import datetime, hashlib, json, pathlib, shutil, sys, zipfile

BUILDS = [
    ("RAK_4631_companion_radio_ble_v2_test", "companion", "Companion, Bluetooth", "A node of your own, used with the MeshCore app on a phone."),
    ("RAK_4631_repeater_v2_test", "repeater", "Repeater", "Passes messages on for everyone in reach."),
    ("RAK_4631_companion_radio_usb_v2_test", "companion", "Companion, USB", "A node of your own, used with a computer over the cable."),
]

source, out, commit = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3]
here = pathlib.Path(__file__).parent
out.mkdir(parents=True)
for name in ("index.html", "style.css", "app.js", "dfu.js"):
    shutil.copy(here / name, out)
shutil.copytree(here / "fonts", out / "fonts")
(out / ".nojekyll").touch()        # GitHub Pages should serve the files as they are

listed = []
for id, role, name, about in BUILDS:
    package, = source.rglob(id + "-*.zip")
    uf2, = source.rglob(id + "-*.uf2")
    folder = out / "firmware" / id
    folder.mkdir(parents=True)
    with zipfile.ZipFile(package) as z:
        parts = json.loads(z.read("manifest.json"))["manifest"]
        assert set(parts) - {"dfu_version"} == {"application"}, "only applications are expected, never a bootloader"
        image = z.read(parts["application"]["bin_file"])
        (folder / "app.bin").write_bytes(image)
        (folder / "app.dat").write_bytes(z.read(parts["application"]["dat_file"]))
    shutil.copy(uf2, folder)
    listed.append(dict(id=id, role=role, name=name, about=about, uf2=uf2.name, sha256=hashlib.sha256(image).hexdigest()))
(out / "firmware" / "builds.json").write_text(json.dumps(dict(
    commit=commit, built=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"), builds=listed), indent=1))
