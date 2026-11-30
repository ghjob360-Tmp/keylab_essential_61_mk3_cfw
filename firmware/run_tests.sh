#!/bin/sh
# Build + patch + run all emulation tests.
#   ./run_tests.sh /path/to/Keylab_Essential_3__1_2_1.kle3
set -e
cd "$(dirname "$0")"
OFFICIAL="$1"
[ -f "$OFFICIAL" ] || { echo "usage: $0 Keylab_Essential_3__1_2_1.kle3"; exit 2; }
./build.sh
python3 patch_kle3.py "$OFFICIAL" -o build/Keylab_Essential_3__1_2_1_klx.kle3
python3 make_webapp.py
python3 -I test/test_klx.py build/Keylab_Essential_3__1_2_1_klx.kle3
mkdir -p build/e2e
node test/e2e.mjs "$OFFICIAL" build/Keylab_Essential_3__1_2_1_klx.kle3 build/e2e
