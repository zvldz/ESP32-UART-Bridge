import shutil
import os

Import("env")

# Verify minimum Arduino framework version (BLE memory management fix)
# Disabled while pinned to 3.3.6 (3.3.7 has BTDM regression on MiniKit BLE)
# MIN_ARDUINO_VERSION = (3, 3, 7)
#
# try:
#     arduino_ver = env.GetProjectOption("platform_packages", [])
#     # Get Arduino version from platform package metadata
#     platform = env.PioPlatform()
#     pkg = platform.get_package("framework-arduinoespressif32")
#     ver = pkg.metadata.version
#     current = (ver.major, ver.minor, ver.patch)
#     if current < MIN_ARDUINO_VERSION:
#         min_str = ".".join(str(x) for x in MIN_ARDUINO_VERSION)
#         cur_str = ".".join(str(x) for x in current)
#         env.Exit(f"[ERROR] Arduino framework {cur_str} is too old. Minimum required: {min_str} (BLE fix: esp32-hal-bt-mem.h)")
#     else:
#         print(f"[INFO] Arduino framework version: {ver} (>= {'.'.join(str(x) for x in MIN_ARDUINO_VERSION)} OK)")
# except Exception as e:
#     print(f"[WARNING] Could not verify Arduino framework version: {e}")

build_env = env["PIOENV"]

print("[INFO] custom sdkconfig copy script STARTED")
print("[INFO] Current environment:", env["PIOENV"])

# A custom board env (platformio_local*.ini) has no sdkconfig file of its own and names
# the supported env whose sdkconfig it uses: custom_sdkconfig_env = minikit_production
sdkconfig_env = env.GetProjectOption("custom_sdkconfig_env", "") or build_env

sdkconfig_src = os.path.join("sdkconfig", f"sdkconfig.{sdkconfig_env}.defaults")
sdkconfig_dst = "sdkconfig.defaults"

# Without a matching file the root sdkconfig.defaults would be whatever the previous
# build copied there (possibly another chip), so stop instead of building with it
if not os.path.isfile(sdkconfig_src):
    print(f"[ERROR] {sdkconfig_src} not found. A custom env must set "
          f"custom_sdkconfig_env to a supported env name (e.g. minikit_production)")
    env.Exit(1)

print(f"[INFO] Using {sdkconfig_src} → {sdkconfig_dst}")
shutil.copyfile(sdkconfig_src, sdkconfig_dst)
