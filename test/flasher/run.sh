#!/usr/bin/env bash
# Usage: test/flasher/run.sh [folder for screenshots]
# Tests the web flasher without a device. Needs node, objcopy and adafruit-nrfutil, and playwright for the page itself.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
flasher="$here/../../flasher"
work="$(mktemp -d)"
trap 'rm -rf "${work:?}"' EXIT

package() {   # name, size
  python3 -c 'import random, sys; random.seed(sys.argv[1]); open(sys.argv[2], "wb").write(random.randbytes(int(sys.argv[3])) + bytes([0xC0, 0xDB, 0xDC, 0xDD]) * 100)' "$1" "$work/x.bin" "$2"
  objcopy -I binary -O ihex --change-addresses 0x26000 "$work/x.bin" "$work/x.hex"
  adafruit-nrfutil dfu genpkg --dev-type 0x0052 --application "$work/x.hex" "$work/art/$1-v1.zip" > "$work/log"
  touch "$work/art/$1-v1.uf2"
}
mkdir "$work/art"
package RAK_4631_companion_radio_ble_v2_test 41000
package RAK_4631_repeater_v2_test 487000
package RAK_4631_companion_radio_usb_v2_test 41000
python3 "$flasher/assemble.py" "$work/art" "$work/site" 0123456789

echo "the protocol, compared with adafruit-nrfutil"
python3 "$here/capture.py" "$work/art/RAK_4631_companion_radio_ble_v2_test-v1.zip" "$work/expected" > "$work/log"
built="$work/site/firmware/RAK_4631_companion_radio_ble_v2_test"
node "$here/test.mjs" "$built/app.bin" "$built/app.dat" "$work/expected"

if python3 -c 'import playwright.sync_api' 2> "$work/log"; then
  echo "the page"
  python3 "$here/page_test.py" "$work/site" "$@"
else
  echo "the page: skipped, playwright is not installed"
fi
