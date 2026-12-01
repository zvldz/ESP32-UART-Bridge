"""
Workaround for an arduino-esp32 4.0.0 regression: the BLE library's
GATT-client-disabled stubs (BLERemoteCharacteristic.cpp / BLERemoteDescriptor.cpp)
call log_w() without including cores/esp32/esp32-hal-log.h, which breaks every
NimBLE-only build (Bluedroid GATTC off => stub branch compiled).

The libraries/BLE sources live in the shared framework package, so instead of
editing it by hand we insert the missing include idempotently on every build.
Safe to remove once the fixed core release lands upstream.
"""
import os

from SCons.Script import Import

Import("env")

MARKER = '#include "esp32-hal-log.h"'
FILES = [
    os.path.join("libraries", "BLE", "src", "remote", "BLERemoteCharacteristic.cpp"),
    os.path.join("libraries", "BLE", "src", "remote", "BLERemoteDescriptor.cpp"),
]


def patch_core_ble(env):
    try:
        pkg = env.PioPlatform().get_package_dir("framework-arduinoespressif32")
    except Exception as exc:  # package not resolved yet - nothing to do
        print("[patch_arduino_ble_log] framework dir unavailable:", exc)
        return
    for rel in FILES:
        path = os.path.join(pkg, rel)
        if not os.path.isfile(path):
            continue
        with open(path, "r", encoding="utf-8", errors="ignore") as fh:
            src = fh.read()
        if MARKER in src:
            continue
        idx = src.find("#include")
        if idx == -1:
            patched = MARKER + "\n" + src
        else:
            eol = src.find("\n", idx)
            patched = src[: eol + 1] + MARKER + "\n" + src[eol + 1:]
        with open(path, "w", encoding="utf-8", newline="") as fh:
            fh.write(patched)
        print("[patch_arduino_ble_log] added esp32-hal-log.h include to", os.path.basename(path))


patch_core_ble(env)
