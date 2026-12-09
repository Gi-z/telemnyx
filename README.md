# telemnyx

ESP32-C6 cold-room monitor reporting over a Telnyx IoT SIM to Telnyx Edge Compute.

Work in progress.

## Build and flash

Requires ESP-IDF **v5.4.2**, target **esp32c6**.

```sh
source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
cd firmware
idf.py set-target esp32c6     # first time only
idf.py -p <port> flash monitor
```

### Before the backend exists: dev mode

Readings are POSTed to `INGEST_URL`. Until the backend is up, that's `https://httpbin.org/post`,
which echoes the request instead of answering with per-reading outcomes. To let the queue drain
against it, turn on **DEV ONLY: treat any 2xx response as all readings accepted** in
`idf.py menuconfig` > telemnyx uplink. It's off by default, logs a warning at boot while it's on,
and must stay off with the real backend.

The same menu sets the connection mode (0 = new TLS connection per POST, 1 = keep-alive).

## Host tests

Two components are plain C and are tested on your computer:

- `telemetry`: reading JSON, seq numbering, HMAC signing, response parsing, against the shared
  fixtures in `schema/fixtures/`.
- `store`: the on-flash reading queue (order, reboots, full queue, crash mid-write, corruption),
  against a temp folder.

```sh
source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
cmake -S _components/telemetry/test/host -B build/host-tests && cmake --build build/host-tests
./build/host-tests/test_telemetry
cmake -S _components/store/test/host -B build/store-tests && cmake --build build/store-tests
./build/store-tests/test_store
```

Unity, cJSON and mbedTLS come from the ESP-IDF tree, so nothing else needs installing.

## Provision Wi-Fi (and, later, device keys)

Credentials live in the device's NVS partition, never in source or `sdkconfig`.

1. On the iPhone: Settings > Personal Hotspot > **Allow Others to Join** on, and **Maximize
   Compatibility** on (the C6 is 2.4 GHz only). Keep that screen open while the board first
   connects, because iOS stops advertising an idle hotspot.
2. `cp .env.example .env` and fill it in:
   - `WIFI_SSID` / `WIFI_PASS`. The SSID is the phone's name from Settings > General > About >
     Name. It usually contains a curly apostrophe `’`, not `'`; copy it from there instead of
     typing it.
   - `DEVICE_ID`, `KEY_ID`, `INGEST_URL`. Until the backend exists, `INGEST_URL` is an echo
     endpoint (`https://httpbin.org/post`).
   - `DEVICE_SECRET` is optional. If it's missing, the tool generates a random 32-byte key and
     adds it to `.env`, because the backend needs the same key.
3. Build and flash the NVS image (writes only the `nvs` partition):
   ```sh
   python firmware/tools/gen_nvs.py --port <port>
   ```
4. Reset the board. The log shows `Attempting to connect to SSID: "<name>"` and then `Got IP.`

`firmware/build/nvs/nvs.csv` and `nvs.bin` contain your secrets. They're git-ignored; don't commit them.

Re-provisioning (e.g. a new Wi-Fi password) is safe: `boot_id` and `seq_ceil` live in a separate
`nvs_state` partition that the tool never writes, so `seq` keeps counting up.

**Full factory reset:** `idf.py -p <port> erase-flash`, then flash the app and re-run step 3.
Holding BOOT for 10 s while running restarts the board and (from M1) clears the queued readings
only. It never erases credentials.

### Wi-Fi disconnect reasons you may see

| reason | meaning | usual fix |
|---|---|---|
| 201 | no AP with that SSID found | hotspot not advertising (open its settings screen), Maximize Compatibility off, or SSID typo (curly `’`) |
| 15 / 204 | 4-way handshake failed | wrong password |
| 2 / 8 | auth expired / left | normal during hotspot toggling; the board reconnects by itself |

The board retries 1, 2, 4, 8 s, then every 10 s. If it keeps failing with 201 after airplane mode or
the hotspot was off, open Settings > Personal Hotspot on the iPhone: iOS often doesn't advertise the
hotspot again until that screen is open.
