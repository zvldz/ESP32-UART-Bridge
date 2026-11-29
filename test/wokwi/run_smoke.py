#!/usr/bin/env python3
"""Wokwi boot-smoke runner (tier 2, see TODO "Testing Without Hardware").

Builds a LittleFS image holding the scenario's config.json, merges it with the
firmware into one flash image, boots it headless in Wokwi (wokwi-cli) and
scans the serial log for panics/errors.

Usage:
  python test/wokwi/run_smoke.py [config.json] [--env minikit_production] [--timeout 30000]

Prerequisites: the env is built (pio run -e ...), wokwi-cli installed,
.wokwi-token in the project root.
"""
import argparse
import re
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HOME = os.path.expanduser("~")
PIO_PY = os.path.join(HOME, ".platformio", "penv", "Scripts", "python.exe")
PIO = os.path.join(HOME, ".platformio", "penv", "Scripts", "pio.exe")
ESPTOOL = os.path.join(HOME, ".platformio", "packages", "tool-esptoolpy", "esptool.py")
WOKWI = os.path.join(HOME, ".wokwi", "bin", "wokwi-cli.exe")
BOOT_APP0 = os.path.join(HOME, ".platformio", "packages",
                         "framework-arduinoespressif32", "tools", "partitions", "boot_app0.bin")


def _spiffs_partition(csv_path):
    """(offset, size) of the spiffs (LittleFS) partition in a partition CSV"""
    with open(csv_path, encoding="utf-8") as f:
        for line in f:
            cols = [c.strip() for c in line.split("#")[0].split(",")]
            if len(cols) >= 5 and cols[2] == "spiffs":
                return int(cols[3], 0), int(cols[4], 0)
    raise RuntimeError("no spiffs partition in " + csv_path)


# partitions_custom_4mb.csv (MiniKit / classic ESP32)
SPIFFS_OFFSET, SPIFFS_SIZE = _spiffs_partition(os.path.join(ROOT, "partitions_custom_4mb.csv"))
BOOTLOADER_OFFSET = 0x1000   # classic ESP32 (S3 would be 0x0)

PANIC_MARKERS = ["Guru Meditation", "Backtrace:", "abort()", "assert failed",
                 "rst:0xc", "Stack smashing", "CORRUPTED",
                 "][ERR]"]  # log_msg(LOG_ERROR) as printed by the firmware loggers

# ESP-IDF error lines look like "E (1234) tag: message"
IDF_ERROR = re.compile(r"^E \(\d+\) ", re.MULTILINE)


def run(cmd, **kw):
    print("+ " + " ".join(str(c) for c in cmd))
    return subprocess.run(cmd, check=True, **kw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("config", nargs="?", default=os.path.join(ROOT, "test", "wokwi", "configs", "minikit_usb_log.json"))
    ap.add_argument("--env", default="minikit_production")
    ap.add_argument("--timeout", type=int, default=30000)
    ap.add_argument("--expect", action="append", default=[],
                    help="substring that MUST appear in the firmware output (repeatable)")
    ap.add_argument("--forbid", action="append", default=[],
                    help="substring that must NOT appear in the serial log (repeatable)")
    ap.add_argument("--scenario", help="wokwi-cli automation scenario (YAML); PASS then also "
                                       "requires every scenario step to complete")
    ap.add_argument("--diagram", help="circuit to use instead of test/wokwi/diagrams/default.json "
                                      "(e.g. diagrams/loopback_d1.json)")
    args = ap.parse_args()

    build = os.path.join(ROOT, ".pio", "build", args.env)
    out_dir = os.path.join(ROOT, "test", "wokwi")
    merged = os.path.join(out_dir, "merged.bin")
    serial_log = os.path.join(out_dir, "smoke-serial.log")

    for f, what in [(ESPTOOL, "esptool"), (WOKWI, "wokwi-cli"),
                    (args.config, "scenario config")]:
        if not os.path.isfile(f):
            sys.exit("Missing %s: %s" % (what, f))

    # 1. LittleFS image with the scenario config - built by PlatformIO itself
    # (buildfs picks the mklittlefs variant matching the firmware's littlefs)
    data_dir = os.path.join(ROOT, "data")
    os.makedirs(data_dir, exist_ok=True)
    data_cfg = os.path.join(data_dir, "config.json")
    # data/ is also what `pio run -t uploadfs` flashes to real hardware: keep the
    # previous file and put it back once the image is built
    saved_cfg = open(data_cfg, "rb").read() if os.path.isfile(data_cfg) else None
    shutil.copyfile(args.config, data_cfg)
    env_utf8 = dict(os.environ, PYTHONIOENCODING="utf-8")
    # Always (re)build the firmware first: buildfs alone leaves a stale
    # firmware.bin from whatever was built last (e.g. a mutation-check build)
    run([PIO, "run", "-e", args.env], env=env_utf8, cwd=ROOT, stdout=subprocess.DEVNULL)
    run([PIO, "run", "-e", args.env, "-t", "buildfs"], env=env_utf8, cwd=ROOT)
    if saved_cfg is None:
        os.remove(data_cfg)
    else:
        open(data_cfg, "wb").write(saved_cfg)
    lfs = os.path.join(build, "littlefs.bin")
    shutil.copyfile(lfs, os.path.join(out_dir, "littlefs.bin"))

    # 2. Merge full flash image
    run([PIO_PY, ESPTOOL, "--chip", "esp32", "merge_bin", "-o", merged,
         "--flash_size", "4MB",
         hex(BOOTLOADER_OFFSET), os.path.join(build, "bootloader.bin"),
         "0x8000", os.path.join(build, "partitions.bin"),
         "0xe000", BOOT_APP0,
         "0x10000", os.path.join(build, "firmware.bin"),
         hex(SPIFFS_OFFSET), os.path.join(out_dir, "littlefs.bin")])
    shutil.copyfile(os.path.join(build, "firmware.elf"), os.path.join(out_dir, "firmware.elf"))

    # Custom chips (test/wokwi/chips/*.chip.c): compile when the .wasm is
    # missing or older than its source (wokwi-cli fetches WASI-SDK on first use)
    chips_dir = os.path.join(out_dir, "chips")
    for name in sorted(os.listdir(chips_dir)) if os.path.isdir(chips_dir) else []:
        if not name.endswith(".chip.c"):
            continue
        src = os.path.join(chips_dir, name)
        wasm = src[:-2] + ".wasm"
        if not os.path.exists(wasm) or os.path.getmtime(wasm) < os.path.getmtime(src):
            run([WOKWI, "chip", "compile", src, "-o", wasm], cwd=chips_dir)

    # Circuit for this run: wokwi-cli reads diagram.json next to wokwi.toml
    diagram = args.diagram or os.path.join(out_dir, "diagrams", "default.json")
    shutil.copyfile(diagram, os.path.join(out_dir, "diagram.json"))

    # 3. Headless Wokwi run (wokwi.toml in test/wokwi points at merged.bin)
    with open(os.path.join(ROOT, ".wokwi-token")) as f:
        token = f.read().strip()
    env = dict(os.environ, WOKWI_CLI_TOKEN=token)
    # Timeout exit is EXPECTED (firmware runs forever); real failures are in the log.
    # "API Error" is the simulator service dropping the session (e.g. the free
    # license allows one simulation at a time - a VS Code run blocks this one):
    # retry a couple of times, and never report it as a firmware failure.
    for attempt in range(3):
        if os.path.exists(serial_log):
            os.remove(serial_log)
        cmd = [WOKWI, "--timeout", str(args.timeout), "--serial-log-file", serial_log]
        if args.scenario:
            cmd += ["--scenario", os.path.abspath(args.scenario)]
        r = subprocess.run(cmd + [out_dir], env=env, capture_output=True, text=True, errors="replace")
        print(r.stdout[-3000:])
        if r.stderr.strip():
            print("[wokwi-cli stderr] " + r.stderr.strip()[-1500:])
        out = r.stdout + r.stderr
        # Wokwi closes the session with "API Error ... 1006" right AFTER a
        # scenario completes - that is a finished run, not a service failure
        if "Scenario completed successfully" in out:
            break
        # A session that never reached "Starting simulation" is a service-side
        # failure too (it happened silently, with only the version banner printed)
        if "API Error" not in out and "Starting simulation" in out:
            break
        print("Wokwi session failed (attempt %d/3) - another simulation running? retrying in 15 s" % (attempt + 1))
        time.sleep(15)
    else:
        print("\n===== SMOKE VERDICT =====")
        print("INFRA ERROR - Wokwi simulation service unavailable (not a firmware result)")
        sys.exit(2)

    # 4. Verdict
    if not os.path.isfile(serial_log):
        sys.exit("No serial log produced")
    with open(serial_log, errors="replace") as f:
        log = f.read()
    hits = [m for m in PANIC_MARKERS + args.forbid if m in log]
    if IDF_ERROR.search(log):
        hits.append("ESP-IDF error line")
    print("\n===== SMOKE VERDICT =====")
    print("Scenario: %s | env: %s | %d bytes of serial output" % (
        os.path.basename(args.config), args.env, len(log)))
    if hits:
        print("FAIL - markers found: %s" % ", ".join(hits))
        for line in log.splitlines():
            if any(m in line for m in hits) or IDF_ERROR.match(line):
                print("  > " + line.strip())
        sys.exit(1)
    # Absence of panics proves nothing if the firmware printed nothing: require
    # output AFTER the ROM bootloader hands over to the app ("entry 0x...")
    entry = log.rfind("entry 0x")
    app_output = log[log.find("\n", entry) + 1:].strip() if entry >= 0 else ""
    if not app_output:
        print("FAIL - no firmware output after bootloader handoff (silent or stuck boot)")
        sys.exit(1)
    missing = [e for e in args.expect if e not in app_output]
    if missing:
        print("FAIL - expected output not found: %s" % ", ".join(missing))
        sys.exit(1)
    if args.scenario and r.returncode != 0:
        print("FAIL - scenario did not complete (wokwi-cli exit %d): a wait-serial/expect step "
              "was never satisfied" % r.returncode)
        sys.exit(1)
    print("PASS - firmware output present, no panic/error markers%s" %
          (", scenario completed" if args.scenario else ""))


if __name__ == "__main__":
    main()
