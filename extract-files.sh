#!/bin/bash
#
# Copyright (C) 2016 The CyanogenMod Project
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

set -e

# Load extractutils and do some sanity checks
MY_DIR="${BASH_SOURCE%/*}"
if [[ ! -d "$MY_DIR" ]]; then MY_DIR="$PWD"; fi

CM_ROOT="$MY_DIR"/../../..

HELPER="$CM_ROOT"/tools/extract-utils/extract_utils.sh
if [ ! -f "$HELPER" ]; then
    echo "Unable to find helper script at $HELPER"
    exit 1
fi
. "$HELPER"

patch_blob_hex() {
    python3 - "$1" "$2" "$3" "$4" <<'EOF'
import pathlib, sys
p = pathlib.Path(sys.argv[1])
off = int(sys.argv[2], 16)
old = bytes.fromhex(sys.argv[3])
new = bytes.fromhex(sys.argv[4])
data = bytearray(p.read_bytes())
cur = bytes(data[off:off+len(old)])
if cur == old:
    data[off:off+len(new)] = new
    p.write_bytes(data)
elif cur != new:
    raise SystemExit(f"Unexpected bytes in {p} at 0x{off:x}: {cur.hex()}")
EOF
}

function blob_fixup() {
    case "${1}" in
        lib/hw/camera.vendor.msm8952.so)
            patch_blob_hex "${2}" 0x3aea0 2de9f04f 00207047
            ;;
        vendor/lib/libmmqjpeg_codec.so)
            patch_blob_hex "${2}" 0x2a94c 01 09
            ;;
        vendor/lib/libqomx_jpegenc.so)
            patch_blob_hex "${2}" 0x21bcc 01 09
            ;;
        vendor/lib/libqomx_jpegenc_pipe.so)
            patch_blob_hex "${2}" 0x25b68 01 09
            ;;
        vendor/lib/libqomx_jpegdec.so)
            patch_blob_hex "${2}" 0x12cd0 01 09
            ;;
    esac
}

while getopts ":nhsd:" options
do
  case $options in
    n ) CLEANUP="false" ;;
    d ) SRC=$OPTARG ;;
    s ) SETUP=1 ;;
    h ) echo "Usage: `basename $0` [OPTIONS] "
        echo "  -n  No cleanup"
        echo "  -d  Fetch blob from filesystem"
        echo "  -s  Setup only, no extraction"
        echo "  -h  Show this help"
        exit ;;
    * ) ;;
  esac
done

if [ -z $SRC ]; then
  SRC=adb
fi

if [ -n "$SETUP" ]; then
    # Initialize the helper for common
    setup_vendor "$DEVICE_COMMON" "$VENDOR" "$CM_ROOT" true false
    "$MY_DIR"/setup-makefiles.sh false

    if [ -s "$MY_DIR"/../$DEVICE/proprietary-files.txt ]; then
        # Initalize the helper for device
        setup_vendor "$DEVICE" "$VENDOR" "$CM_ROOT" false false
        "$MY_DIR"/setup-makefiles.sh false
    fi
else
    # Initialize the helper for common
    setup_vendor "$DEVICE_COMMON" "$VENDOR" "$CM_ROOT" true "$CLEANUP"

    extract "$MY_DIR"/proprietary-files.txt "$SRC"

    if [ -s "$MY_DIR"/../$DEVICE/proprietary-files.txt ]; then
        # Reinitialize the helper for device
        setup_vendor "$DEVICE" "$VENDOR" "$CM_ROOT" false "$CLEANUP"

        extract "$MY_DIR"/../$DEVICE/proprietary-files.txt "$SRC"
    fi

    "$MY_DIR"/setup-makefiles.sh "$CLEANUP"
fi
