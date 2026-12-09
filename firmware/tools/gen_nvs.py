#!/usr/bin/env python3
# Build the NVS partition image that provisions a device.
#
#   .env  ->  build/nvs/nvs.csv  ->  nvs_partition_gen.py  ->  build/nvs/nvs.bin
#
# Run from an ESP-IDF 5.4.2 shell (source export.sh first):
#   python firmware/tools/gen_nvs.py                      # just build nvs.bin
#   python firmware/tools/gen_nvs.py --port /dev/cu.xxx   # build and flash it
#
# Flashing writes only the nvs partition. The app is untouched.
# nvs.csv and nvs.bin contain secrets. They're git-ignored. Never commit them.

import argparse
import csv
import os
import subprocess
import sys

NAMESPACE = "tlm"

# .env variable -> (nvs key, nvs encoding). nvs keys are at most 15 chars.
ENV_TO_NVS = [
    ("WIFI_SSID", "wifi_ssid", "string"),
    ("WIFI_PASS", "wifi_pass", "string"),
]

# required .env variables. WIFI_PASS may be empty for an open network.
REQUIRED = ["WIFI_SSID"]

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
FIRMWARE_DIR = os.path.dirname(TOOLS_DIR)
REPO_DIR = os.path.dirname(FIRMWARE_DIR)


def read_env(path):
    # KEY=VALUE per line. everything after the first '=' is the value, as is.
    # surrounding double quotes are removed. blank lines and # comments are skipped.
    values = {}
    with open(path, encoding="utf-8") as f:
        for line_number, line in enumerate(f, 1):
            line = line.rstrip("\r\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            if "=" not in line:
                sys.exit(f"{path}:{line_number}: expected KEY=VALUE")
            key, value = line.split("=", 1)
            key = key.strip()
            if len(value) >= 2 and value[0] == '"' and value[-1] == '"':
                value = value[1:-1]
            values[key] = value
    return values


def nvs_partition_size():
    # read the nvs size from partitions.csv so the image always matches the table.
    with open(os.path.join(FIRMWARE_DIR, "partitions.csv"), encoding="utf-8") as f:
        for line in f:
            if line.lstrip().startswith("#"):
                continue
            fields = [x.strip() for x in line.split(",")]
            if len(fields) >= 5 and fields[0] == "nvs":
                return fields[4]
    sys.exit("partitions.csv: no nvs partition found")


def main():
    parser = argparse.ArgumentParser(description="Build (and optionally flash) nvs.bin from .env")
    parser.add_argument("--env", default=os.path.join(REPO_DIR, ".env"), help="path to .env")
    parser.add_argument("--port", help="serial port; if given, flash nvs.bin to the device")
    args = parser.parse_args()

    idf_path = os.environ.get("IDF_PATH")
    if not idf_path:
        sys.exit("IDF_PATH is not set. Source esp-idf-v5.4.2/export.sh first.")

    if not os.path.exists(args.env):
        sys.exit(f"{args.env} not found. Copy .env.example to .env and fill it in.")

    env = read_env(args.env)
    for name in REQUIRED:
        if not env.get(name):
            sys.exit(f"{args.env}: {name} is missing or empty")

    if len(env["WIFI_SSID"].encode("utf-8")) > 32:
        sys.exit("WIFI_SSID is longer than 32 bytes")
    if len(env.get("WIFI_PASS", "").encode("utf-8")) > 64:
        sys.exit("WIFI_PASS is longer than 64 bytes")

    out_dir = os.path.join(FIRMWARE_DIR, "build", "nvs")
    os.makedirs(out_dir, exist_ok=True)
    csv_path = os.path.join(out_dir, "nvs.csv")
    bin_path = os.path.join(out_dir, "nvs.bin")

    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(["key", "type", "encoding", "value"])
        writer.writerow([NAMESPACE, "namespace", "", ""])
        for env_name, nvs_key, encoding in ENV_TO_NVS:
            if env_name in env:
                writer.writerow([nvs_key, "data", encoding, env[env_name]])

    generator = os.path.join(
        idf_path, "components", "nvs_flash", "nvs_partition_generator", "nvs_partition_gen.py"
    )
    size = nvs_partition_size()
    subprocess.run(
        [sys.executable, generator, "generate", csv_path, bin_path, size], check=True
    )

    # never print values. ssid is shown with repr() so stray spaces or curly quotes are visible.
    print(f"Wrote {bin_path} ({size}). namespace={NAMESPACE} wifi_ssid={env['WIFI_SSID']!r}")

    if args.port:
        parttool = os.path.join(idf_path, "components", "partition_table", "parttool.py")
        subprocess.run(
            [
                sys.executable,
                parttool,
                "--port",
                args.port,
                "--partition-table-file",
                os.path.join(FIRMWARE_DIR, "partitions.csv"),
                "write_partition",
                "--partition-name",
                "nvs",
                "--input",
                bin_path,
            ],
            check=True,
        )
        print("Flashed nvs partition. Reset the board.")


if __name__ == "__main__":
    main()
