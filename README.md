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

## Host tests

The `telemetry` component (reading JSON, seq numbering, HMAC signing, response parsing) is plain C
and is tested on your computer, against the shared fixtures in `schema/fixtures/`:

```sh
source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
cmake -S _components/telemetry/test/host -B build/host-tests
cmake --build build/host-tests
./build/host-tests/test_telemetry
```

Unity, cJSON and mbedTLS come from the ESP-IDF tree, so nothing else needs installing.

## Provision Wi-Fi (and, later, device keys)

Credentials live in the device's NVS partition, never in source or `sdkconfig`.

1. On the iPhone: Settings > Personal Hotspot > **Allow Others to Join** on, and **Maximize
   Compatibility** on (the C6 is 2.4 GHz only). Keep that screen open while the board first
   connects, because iOS stops advertising an idle hotspot.
2. `cp .env.example .env` and set `WIFI_SSID` / `WIFI_PASS`. The SSID is the phone's name from
   Settings > General > About > Name. It usually contains a curly apostrophe `’`, not `'`;
   copy it from there instead of typing it.
3. Build and flash the NVS image (writes only the `nvs` partition):
   ```sh
   python firmware/tools/gen_nvs.py --port <port>
   ```
4. Reset the board. The log shows `Attempting to connect to SSID: "<name>"` and then `Got IP.`

`firmware/build/nvs/nvs.csv` and `nvs.bin` contain your secrets. They're git-ignored; don't commit them.

**Full factory reset:** `idf.py -p <port> erase-flash`, then flash the app and re-run step 3.
Holding BOOT for 10 s while running restarts the board and (from M1) clears the queued readings
only. It never erases credentials.

### Wi-Fi disconnect reasons you may see

| reason | meaning | usual fix |
|---|---|---|
| 201 | no AP with that SSID found | hotspot not advertising (open its settings screen), Maximize Compatibility off, or SSID typo (curly `’`) |
| 15 / 204 | 4-way handshake failed | wrong password |
| 2 / 8 | auth expired / left | normal during hotspot toggling; the board reconnects by itself |
