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
            # Disable legacy display.qservice IPC
            patch_blob_hex "${2}" 0x3aea0 2de9f04f 00207047
            # Disable SecCameraPreviewFrameScheduler SurfaceFlinger VSync polling
            patch_blob_hex "${2}" 0x8b794 2de9f047 00207047
            patch_blob_hex "${2}" 0x8b9d8 2de9f04f05462ded068b012085b00c46a9f7c6ee0646 00220023c0e90023c0e90223c1e91423c1e916237047
            # Redirect persist.debug.sf.showfps -> persist.camera.debug.fps (camera_prop)
            patch_blob_hex "${2}" 0x95431 706572736973742e64656275672e73662e73686f77667073 706572736973742e63616d6572612e64656275672e667073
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
        vendor/etc/init/android.hardware.drm@1.1-service.widevine.rc)
            sed -i \
                -e 's|writepid /dev/cpuset/foreground/tasks|task_profiles ProcessCapacityHigh|g' \
                -e '/start vendor\.move_data_sh/d' \
                -e '/^service vendor\.move_data_sh /,/^$/d' \
                "${2}"
            ;;
        vendor/lib/libqomx_jpegdec.so)
            patch_blob_hex "${2}" 0x12cd0 01 09
            ;;
        lib64/hw/sensors.msm8952.so)
            case "${DEVICE}" in
                gts210velte|gts210vewifi)
                    # Bug #24: HWSensorBase::set_enable - check this->handle == 2 and enable-only before mag buffer/trigger setup
                    patch_blob_hex "${2}" 0x0e93c \
                        bf0a007101040054fa0313aa568f40f801008092e00316aa47eaff97f70300aa60000090009c3391e2031f32e10316aa51e9ff97480340f9e97f60b22981178b29fd609306696938 \
                        34040036682e42b91f090071c10300547a220091560340f901008092e00316aa45eaff97f70300aa60000090009c3391e2031f32e10316aa4fe9ff97480340f9e90600d106696938
                    # Bug #25: Magnetometer::set_enable - gate Magnetic_Enable/Disable on 64-bit enabled_mask instead of single enabled byte
                    patch_blob_hex "${2}" 0x0f110 \
                        88624039f303022af503012a8800003575000036a7e8ff970500001488000034a802001248000037 \
                        882640f9f303022a3500001295000034e80000b5a7e8ff9705000014082dd39a1f0500f141000054
                    ;;
            esac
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
