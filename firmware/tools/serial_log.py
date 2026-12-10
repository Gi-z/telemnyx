#!/usr/bin/env python3
# Logs the board's serial output to a file, like `idf.py monitor | tee`, but without needing a
# terminal, so it can run in the background (gate checks, benchmark runs).
#
#   ~/.espressif/python_env/idf5.4_py3.12_env/bin/python firmware/tools/serial_log.py \
#       /dev/tty.usbmodem2101 gate-checks.log
#
# Resets the board once at start (RTS pulse on the C6's USB-Serial-JTAG), so the boot banner is in
# the log. If the board is unplugged, it notes that once and reopens the port when it comes back.
# Uses pyserial from the ESP-IDF Python environment.

import argparse
import time

import serial

RETRY_DELAY = 1  # seconds between tries to reopen a lost port


def note(out, message: str):
    out.write(f"--- serial_log: {message} at {time.strftime('%Y-%m-%d %H:%M:%S')} ---\n".encode())


def open_port(port: str) -> serial.Serial:
    """
        Opens the port with DTR and RTS low, so opening it doesn't reset the board or hold it
        in download mode.
    """
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 0.5
    s.dtr = False
    s.rts = False
    s.open()
    return s


def reset_board(s: serial.Serial):
    s.rts = True
    time.sleep(0.1)
    s.rts = False


def main():
    parser = argparse.ArgumentParser(description="Log the board's serial output to a file.")
    parser.add_argument("port", help="Serial port, e.g. /dev/tty.usbmodem2101.")
    parser.add_argument("log", help="File to append the output to.")
    parser.add_argument("--no-reset", action="store_true", default=False,
                        help="Don't reset the board at start. (Default: reset)")
    args = parser.parse_args()

    reset_pending = not args.no_reset
    lost = False
    with open(args.log, "ab", buffering=0) as out:
        while True:
            try:
                s = open_port(args.port)
            except serial.SerialException:
                if not lost:
                    note(out, f"waiting for {args.port}")
                    lost = True
                time.sleep(RETRY_DELAY)
                continue

            note(out, f"opened {args.port}")
            lost = False
            if reset_pending:
                reset_board(s)
                reset_pending = False

            try:
                while True:
                    data = s.read(4096)
                    if data:
                        out.write(data)
            except (serial.SerialException, OSError) as e:
                note(out, f"port lost ({e.__class__.__name__})")
                lost = True
                s.close()
                time.sleep(RETRY_DELAY)


if __name__ == "__main__":
    main()
