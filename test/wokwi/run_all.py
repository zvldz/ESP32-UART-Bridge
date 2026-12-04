#!/usr/bin/env python3
"""Run every Wokwi regression scenario and print a summary table.

Each case = scenario config (LittleFS) + circuit + optional automation scenario
+ expected/forbidden strings. Cases run sequentially (the free Wokwi license
allows one simulation at a time). Exit code 0 only if every case passes.

Usage:  python test/wokwi/run_all.py [name-filter]
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
C = lambda *p: os.path.join(HERE, *p)

CASES = [
    {   # Boot + config from LittleFS + WiFi client + web server start
        "name": "boot_web",
        "config": C("configs", "minikit_web.json"),
        "expect": ["D2=6", "USB logging", "setup() complete", "Async web server started"],
    },
    {   # S4-004 regression: output-only SBUS role must install its UART driver
        "name": "sbus_out_d3_S4-004",
        "config": C("configs", "minikit_sbus_out_d3.json"),
        "expect": ["D3=5", "setup() complete"],
        "forbid": ["rx buffer length error", "UART driver install failed"],
    },
    {   # Data path: console -> D2 -> bridge -> UART1 TX -> jumper -> UART1 RX -> bridge -> D2
        "name": "bridge_loopback",
        "config": C("configs", "minikit_bridge_usb_uart1.json"),
        "diagram": C("diagrams", "loopback_d1.json"),
        "scenario": C("scenarios", "bridge_loopback.yaml"),
    },
    {   # Data path: CRSF frames at 420000 into D1 -> text on D2 (checks S6-001 end-to-end)
        "name": "crsf_text_S6-001",
        "config": C("configs", "minikit_crsf_text.json"),
        "diagram": C("diagrams", "crsf_inject_d1.json"),
        "scenario": C("scenarios", "crsf_text.yaml"),
    },
    {   # Data path: inverted SBUS 8E2 into D3 -> SbusRouter -> USB text (MiniKit box topology)
        "name": "sbus_d3_text",
        "config": C("configs", "minikit_sbus_d3_text.json"),
        "diagram": C("diagrams", "inject_d3.json"),
        "scenario": C("scenarios", "sbus_text_d3.yaml"),
    },
    {   # SBUS failover D1 -> D3 -> D1 with two generator chips (router priority + anti-flap)
        "name": "sbus_failover",
        "config": C("configs", "minikit_sbus_failover.json"),
        "diagram": C("diagrams", "sbus_failover.json"),
        "scenario": C("scenarios", "sbus_failover.yaml"),
        "timeout": 40000,
    },
    {   # S6-005: D1 keeps streaming with the failsafe flag (radio link lost) -> router leaves it
        "name": "sbus_failsafe_failover_S6-005",
        "config": C("configs", "minikit_sbus_failover.json"),
        "diagram": C("diagrams", "sbus_failover.json"),
        "scenario": C("scenarios", "sbus_failsafe_failover.yaml"),
        "timeout": 40000,
    },
]


def main():
    flt = sys.argv[1] if len(sys.argv) > 1 else ""
    results = []
    for case in CASES:
        if flt and flt not in case["name"]:
            continue
        cmd = [sys.executable, C("run_smoke.py"), case["config"], "--env", "wokwi_diag",
               "--timeout", str(case.get("timeout", 30000))]
        if "diagram" in case:
            cmd += ["--diagram", case["diagram"]]
        if "scenario" in case:
            cmd += ["--scenario", case["scenario"]]
        for e in case.get("expect", []):
            cmd += ["--expect", e]
        for f in case.get("forbid", []):
            cmd += ["--forbid", f]
        print("=== %s ===" % case["name"], flush=True)
        r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
        verdict = next((l for l in r.stdout.splitlines()
                        if l.startswith(("PASS", "FAIL", "INFRA ERROR"))), "NO VERDICT")
        print("  " + verdict, flush=True)
        results.append((case["name"], r.returncode, verdict))

    print("\n===== WOKWI REGRESSION SUMMARY =====")
    for name, rc, verdict in results:
        status = "PASS" if rc == 0 else ("INFRA" if rc == 2 else "FAIL")
        print("%-22s %-5s %s" % (name, status, verdict[:90]))
    failed = [n for n, rc, _ in results if rc != 0]
    print("%d/%d passed" % (len(results) - len(failed), len(results)))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
