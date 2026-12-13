#!/usr/bin/env python3
"""Hold the main thread at a guest reset until the vCPU waits or the watchdog fires."""

import os
from pathlib import Path
import re
import subprocess
import sys


GDB_COMMANDS = """set pagination off
set confirm off
set print thread-events off
rbreak ^qemu_system_reset_request
run
disable breakpoints
set scheduler-locking on
break qemu_cond_wait_impl
rbreak ^scu_wdt_timer_reset
continue
set scheduler-locking off
disable breakpoints
continue
"""


def check_reset(thread):
    command = [
        sys.executable, Path(__file__).with_name("unit.py"),
        "-d", "generic-pmb8876", "-u", "scu-reset", "--no-build", "-t", "25", "--",
        "--qemu-accel", f"tcg,thread={thread},vcpu-timers=on,cross-page-links=on",
        "--qemu-run-with-gdb", "--trace-log", "scu", "--trace-io", "scu",
    ]
    result = subprocess.run(command, input=GDB_COMMANDS, text=True, errors="replace",
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            env=dict(os.environ, LC_ALL="C", DEBUGINFOD_URLS=""))
    log = result.stdout
    hits = re.findall(r"hit Breakpoint .*? in (\w+)", log)
    if result.returncode or "PASS (0 failed)" not in log:
        raise SystemExit(log)
    if hits != ["qemu_system_reset_request", "qemu_cond_wait_impl"]:
        raise SystemExit(f"{log}\nUnexpected reset sequence: {hits}")
    reset = log.partition("(SCU_RST_CON)")[2]
    cause = next((line for line in reset.splitlines() if "(SCU_RST_SR)" in line), "")
    if "HDRST" not in cause:
        raise SystemExit(f"{log}\nExpected HDRST after SCU_RST_CON")
    print(f"PASS thread={thread}: guest reset before watchdog expiry")


if __name__ == "__main__":
    for mode in ("multi", "single"):
        check_reset(mode)
