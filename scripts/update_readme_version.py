Import("env")

import re
from pathlib import Path

# === Correct paths for this project structure ===
defines_path = Path("src/defines.h")
readme_path = Path("README.md")

# === Read version from defines.h ===
if not defines_path.exists():
    print(f"❌ Error: defines.h not found at {defines_path}")
else:
    defines_text = defines_path.read_text(encoding="utf-8")
    # Version may carry a pre-release suffix, e.g. "2.30.0-alpha"
    version_match = re.search(r'#define\s+DEVICE_VERSION\s+"(\d[\w.\-]*)"', defines_text)
    if not version_match:
        print("❌ Error: DEVICE_VERSION not found in defines.h")
    else:
        version = version_match.group(1)
        print(f"📦 Found firmware version: {version}")

        # The README badge advertises the latest STABLE release only.
        # Pre-release versions (e.g. 2.30.0-alpha) live in defines.h, the web
        # UI and release artifact names - the badge is left untouched for them.
        if not re.fullmatch(r"[\d.]+", version):
            print(f"ℹ️ Pre-release version {version} — README badge not updated (stable only).")
        elif not readme_path.exists():
            print(f"❌ Error: README.md not found at {readme_path}")
        else:
            readme_text = readme_path.read_text(encoding="utf-8")
            # shields.io static badge: a literal dash in the message must be
            # escaped as "--" (plain dash is the label/message/color separator)
            badge_version = version.replace("-", "--")
            # Anchor the message part on the fixed badge color
            badge_pattern = r'(https://img\.shields\.io/badge/Version-)(.*?)(-brightgreen)'

            match = re.search(badge_pattern, readme_text)
            if match:
                current_version = match.group(2)
                if current_version == badge_version:
                    print("⚠️ No changes made to README.md — version already up to date.")
                else:
                    new_readme_text, count = re.subn(
                        badge_pattern,
                        lambda m: f"{m.group(1)}{badge_version}{m.group(3)}",
                        readme_text
                    )
                    readme_path.write_text(new_readme_text, encoding="utf-8")
                    print(f"✅ Updated firmware badge in README.md to version {version}")
                    print(f"   Badge text: {badge_version}")
            else:
                print("⚠️ Warning: No firmware version badge found in README.md.")
                print("ℹ️ Make sure it matches this pattern exactly:")
                print("   [![Version](https://img.shields.io/badge/Version-x.y.z-brightgreen)]()")