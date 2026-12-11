#!/usr/bin/env python3
# Where the board's CPU time goes, from program-counter samples taken over the ESP32-C6's built-in
# USB-JTAG. No reflash: OpenOCD halts the running board briefly, reads the PC and resumes it, as
# often as it can (about 29 samples a second), and logs each PC:
#
#   O=~/.espressif/tools/openocd-esp32/<version>/openocd-esp32
#   $O/bin/openocd -s $O/share/openocd/scripts -f board/esp32c6-builtin.cfg \
#       -c "adapter serial <board's USB serial, the Wi-Fi MAC>" -c init \
#       -c "profile 120 gmon.out" -c shutdown > profile.log 2>&1
#
#   python3 tools/pc_profile.py bench/raw/profile/profile_fresh.log [more logs]
#
# The gmon.out OpenOCD writes isn't usable here: gprof can't find ESP-IDF's code sections. So
# this maps the logged PCs to functions itself, from the app ELF and the chip's ROM ELF (`nm`),
# and groups them by subsystem. The ELF must be the build that's on the board: compare the app
# descriptor (version, build time) first, e.g. with "mdw 0x420c0020 60" in OpenOCD.
#
# Each halt also stalls the board's system timer, so its clock runs slow while it's sampled
# (about 5 readings per 120 s at a 10 s interval). Which code runs doesn't change, so the shares
# are valid; absolute times per reading aren't measured.
# Standard library only, plus the ESP-IDF toolchain's nm.

import argparse
import bisect
import collections
import glob
import os
import re
import subprocess

TOOLS = os.path.expanduser("~/.espressif/tools")
DEFAULT_ELF = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "firmware", "build",
                           "telemnyx.elf")
PC_LINE = re.compile(r"Target halted, PC=0x([0-9A-Fa-f]+)")

IDLE = "idle (waiting for an interrupt)"
# first match wins
GROUPS = [
    (IDLE, r"^esp_cpu_wait_for_intr$|^prvIdleTask"),
    ("TLS and crypto", (r"mbedtls|^mpi_|^esp_(aes|sha|ecc|mpi|ds|hmac)|^ets_sha|^sha|^aes|^ecdsa"
                       r"|^x509|^asn1|^gcm|^ecdh|^esp_crypto")),
    ("Wi-Fi and radio", (r"^ieee80211|^wifi|^esp_wifi|^pm_|^ppx?|^lmac|^hal_mac|^ic_|^wdev"
                        r"|^rcUpdate|^esf_|^trc_|^phy|^ram_|^rom_|^wpa|^tx_|^rx_|^mac_|^modem_"
                        r"|^coex|^esp_phy|^chm_|^sta_|^cnx_|^scan_|^rc_|^ht_|^set_chan")),
    ("TCP/IP (lwIP)", (r"^tcp|^ip4|^ip_|^lwip|^netconn|^netif|^pbuf|^sys_|^etharp|^udp|^dns"
                      r"|^esp_netif|^sntp|^memp")),
    ("HTTP client", r"^esp_http|^http_|^esp_transport|^esp_tls"),
    ("flash and storage", r"spi_flash|^esp_flash|^lfs|^nvs|^esp_partition|^memspi|^cache_hal"),
    ("logging and console", (r"^uart|^esp_log|^vprintf|^_vfprintf|^__sfvwrite|^esp_rom_printf"
                            r"|^ets_printf|^usb_serial")),
    ("FreeRTOS and interrupts", (r"^x[A-Z]|^v[A-Z]|^prv|^port|^SysTick|^_interrupt|^shared_intr"
                                r"|^tick_hook|^esp_timer|^esp_intr")),
    ("timers, watchdog, LEDs", (r"^systimer|^lp_timer|^wdt_|^esp_task_wdt|^task_wdt|^rmt_"
                               r"|^esp_vApplicationTickHook|^ets_delay_us"
                               r"|^find_entry_from_task")),
    ("C library and heap", (r"^mem(cpy|set|move|cmp)|^str|^malloc|^free$|^calloc|^realloc"
                           r"|^heap_|^multi_heap|^tlsf")),
]


def find_one(pattern: str) -> str:
    matches = sorted(glob.glob(os.path.join(TOOLS, pattern)))
    if not matches:
        raise SystemExit(f"Not found under {TOOLS}: {pattern}")
    return matches[-1]


def load_symbols(nm: str, elfs: list) -> tuple:
    """
        Sorted function symbols from each ELF: (starts, sizes, names).
    """
    rows = []
    for elf in elfs:
        out = subprocess.run([nm, "-n", "-S", "--defined-only", elf], capture_output=True,
                             text=True, check=True).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) == 4 and parts[2].lower() in ("t", "w"):
                rows.append((int(parts[0], 16), int(parts[1], 16), parts[3]))
    rows.sort()
    return [r[0] for r in rows], [r[1] for r in rows], [r[2] for r in rows]


def function_at(symbols: tuple, pc: int) -> str:
    starts, sizes, names = symbols
    i = bisect.bisect_right(starts, pc) - 1
    if i >= 0 and pc < starts[i] + max(sizes[i], 1):
        return names[i]
    return f"?{pc:#x}"


def group_of(function: str) -> str:
    for label, pattern in GROUPS:
        if re.search(pattern, function):
            return label
    return "other"


def report(path: str, symbols: tuple, top: int):
    with open(path, errors="replace") as f:
        pcs = [int(m, 16) for m in PC_LINE.findall(f.read())]
    if not pcs:
        print(f"{path}: no PC samples")
        return
    groups = collections.Counter()
    busy_functions = collections.Counter()
    for pc in pcs:
        function = function_at(symbols, pc)
        group = group_of(function)
        groups[group] += 1
        if group != IDLE:
            busy_functions[function] += 1
    total = len(pcs)
    busy = total - groups[IDLE]
    name = os.path.basename(path)
    print(f"{name}: {total} samples, CPU busy {busy} ({100 * busy / total:.1f}%)")
    for group, count in groups.most_common():
        of_busy = "" if group == IDLE else f"  {100 * count / busy:5.1f}% of busy"
        print(f"  {100 * count / total:6.2f}%  {count:5d}  {group}{of_busy}")
    top_list = ", ".join(f"{name} {count}" for name, count in busy_functions.most_common(top))
    print(f"  top busy functions: {top_list}")


def main():
    parser = argparse.ArgumentParser(description="Map OpenOCD PC samples to functions.")
    parser.add_argument("logs", nargs="+", help="OpenOCD logs from a `profile` run.")
    parser.add_argument("--elf", default=DEFAULT_ELF,
                        help="App ELF, the build on the board. (Default: firmware/build)")
    parser.add_argument("--top", type=int, default=10,
                        help="Busy functions to list per log. (Default: 10)")
    args = parser.parse_args()

    nm = find_one("riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-nm")
    rom_elf = find_one("esp-rom-elfs/*/esp32c6_rev0_rom.elf")
    symbols = load_symbols(nm, [args.elf, rom_elf])
    for path in args.logs:
        report(path, symbols, args.top)


if __name__ == "__main__":
    main()
