# KNX ↔ OpenTherm bridge (ESP32-S3)

Couples a **Berker B.IQ room temperature controller (RTR)** on KNX to a **heat pump with an OpenTherm
interface**, without Home Assistant and without a commercial OpenTherm gateway.
The ESP32 is the OpenTherm **master** (thermostat). It talks to the KNX bus through a **KNX IP interface**
(KNXnet/IP tunneling) and has its own minimal tunneling client, so no KNX library is needed.

> **Status: experimental.** Developed and bench-tested with a Berker B.IQ RTR, a KNX IP interface and a
> LEOTRO OpenTherm Master Board (ESP32-S3). Use at your own risk and verify the behaviour of your heat pump
> before leaving it unattended. See [Safety](#safety).

## How it works

```
Berker B.IQ RTR ──KNX──> KNX IP interface ──UDP/LAN──> ESP32-S3 ──OpenTherm──> heat pump
   (PI controller)                                    (this firmware)
```

1. The B.IQ calculates a **continuous control value** (0–100 %, "Heating (1st control circuit)", DPT 5.001).
2. The ESP maps it linearly to a flow temperature: `0 % → flowMin`, `100 % → flowMax`
   (defaults 25 °C … 45 °C) and sends it as `TSet` (OpenTherm ID 1).
3. Heat demand is the **CH enable bit** in the OpenTherm status frame (ID 0). It turns on at
   `demandOn` (default 5 %) and off at `demandOff` (default 0 %), so the heat pump is not started
   by a mere set-point of 25 °C. Without demand the bridge also writes an explicit **TSet = 0**
   (OT ID 1) instead of just stopping, because the heat pump may not follow CH-enable alone.
4. The B.IQ's actual room temperature (DPT 9.001) is forwarded to OT ID 24 and its desired room
   temperature to OT ID 16.
5. Measured flow/return temperature, CH-active and fault bits can be written back to KNX (optional).

OpenTherm IDs used: 0 (status), 1 (TSet), 3 (slave config), 16 (room setpoint), 24 (room temperature),
25 (flow temperature), 28 (return temperature).

### Fail-safe behaviour

- No fresh control value for `ctrlTimeoutMin` (default 20 min) → heat demand off.
- Room temperature older than `roomTimeoutMin` (default 30 min) is no longer forwarded.
- KNX group values are only written back while the OpenTherm link is up.
- The OpenTherm link is polled every second (the specification requires at least one message per second).

## Hardware

- ESP32-S3 board with an OpenTherm master interface. Tested: **LEOTRO OpenTherm Master Board**
  (OT in = GPIO10, OT out = GPIO3, as in the ESPHome naming: seen from the ESP).
- A KNX IP interface with a free tunnel (not a router in routing-only mode).
- Berker B.IQ push button with RTR (order numbers 756635xx … 756656xx).

## Build and flash

Requires [PlatformIO](https://platformio.org/).

```
cp src/secrets.example.h src/secrets.h     # then edit WiFi credentials
pio run -t upload
pio device monitor
```

`src/secrets.h` is in `.gitignore`. It holds only the WiFi credentials, the device host name and an optional
password for the web page. All other settings are stored in flash and edited on the web page.

## First start and web page

After connecting to WiFi the device prints its address on the serial console and (if configured) via syslog:

```
WEB: http://<ip>/  (or http://knx-ot-bridge.local/)
```

The page shows live status (control value, temperatures, demand, OpenTherm link …) and has a form for
every parameter: KNX interface address, all group addresses, the flow temperature range, thresholds, time-outs,
OpenTherm pins, syslog, NTP and time zone. **Save and restart** validates the input, stores it in NVS and reboots.
**Defaults** erases the stored settings. Set `WEB_PASS` in `secrets.h` to protect the page with HTTP basic
authentication (user `admin`). The page uses plain HTTP — use it on a trusted network only.

Outbound group addresses (flow requested, flow measured, return measured, heating active, fault) are
**empty by default** and nothing is sent until you fill them in. The three inbound addresses and the
KNX interface address must be set before the bridge is useful.

## Minimum on/off time of the heat demand (v0.4.4)

The control value of the B.IQ flickers between 0 and about 10 % when little heat is needed. Without a filter every flicker
above "Heat demand ON from" starts the heat pump for a few minutes. "Minimum time demand stays ON / OFF" (default 30 / 20 min,
0 = off) holds each state for at least that long. Starting is delayed by at most the minimum OFF time; a stopped demand
keeps the heat pump running for at most the minimum ON time (at the minimum flow temperature). A missing control value
(fail-safe, KNX lost) still switches the heating off immediately. The log shows `CTRL: demand ON wanted ... held back`.

## Fixed physical address of the tunnel (v0.4.3)

Normally the KNX IP interface gives a new tunnel connection the first free tunnel address, which can occupy the address
that ETS or a Gira HomeServer wants to use. Set "Physical address of this tunnel" (e.g. `1.1.250`) under "KNX connection":
the bridge then asks for exactly that address with an extended connection request (KNXnet/IP tunnelling v2, the same way
ETS does). The address must be one of the tunnel addresses configured on the interface (in ETS). The address that was
really assigned is logged (`KNX: tunnel open, channel N, physical address X`) and shown on the status page. If the interface
does not support this it assigns another address (a warning is logged); if the address is in use or unknown the connection is
refused and the status code is logged. Empty = the interface chooses (as before).

## Alerts on your phone (Prowl, v0.4.1)

Enter your Prowl API key on the web page under "Alerts" (stored in the flash of the device, not shown again; leave the field empty to keep it, `-` removes it). No key = off. A `PROWL_API_KEY` in `secrets.h` still works as a fallback.
The bridge then sends a message when one of these lasts longer than the alert delay (default 5 min, setting
"Alerts"): no KNX tunnel, no OpenTherm connection, heat pump fault bit, no control value from the thermostat
(heating is off), very low memory. A quiet "Resolved" message follows when the problem is gone, and a message
after WiFi was lost for longer than the delay. After every restart a message tells the reason (power, crash,
watchdog, brown-out, web page); crashes and watchdog resets have priority 1. "Send test alert" on the web page tests the key.
Sending runs in its own task and never delays the control loop. The connection to api.prowlapp.com is encrypted,
the server certificate is not verified (only the API key is in the message).

**Automatic recovery of the KNX tunnel:** when the tunnel cannot be opened, the UDP socket is reopened every 30 s.
After 10 minutes without a tunnel (setting "Restart when KNX tunnel is down", 0 = off) the bridge restarts itself
and says so on Prowl. After such a restart the next automatic restart waits 6x longer. While KNX is down the heat pump stays
off (the control value times out), so a restart is safe.

## HTTPS (v0.4)

The web page is served over **HTTPS on port 443**; plain HTTP on port 80 redirects to it
(switch the redirect off under "Web interface" if you also want the page unencrypted).
It uses the HTTPS server that is part of the ESP-IDF (`esp_https_server`, built on esp-tls), so no extra library and no
specific `espressif32` platform version is needed (checked against Arduino-ESP32 2.x / ESP-IDF 4.4 with mbedtls 2.x
and 3.x / ESP-IDF 5 with mbedtls 3.x). If a core has no `esp_https_server`, the page is served over HTTP and says so.

- **Certificate:** on the first start the bridge generates a self-signed certificate (EC P-256, valid 20 years, takes
  well under a second) and stores it in NVS.
- **Browser warning:** a self-signed certificate makes the browser warn once. The fingerprint is shown on the page
  ("HTTPS certificate") so you can compare it.
- **Your own certificate:** paste a certificate and an unencrypted private key (PEM) on the page and press
  "Install and restart", for example one created with `mkcert` or:
  `openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 3650 -subj "/CN=knx-ot-bridge.local" -addext "subjectAltName=DNS:knx-ot-bridge.local,IP:192.168.x.x"`.
  RSA and EC keys work. "Generate new certificate" replaces it with a new self-signed one.
- **If HTTPS cannot start** (for example a rejected certificate) the page falls back to plain HTTP with a warning, so you
  can always repair it from the page.
- The private key is stored in the NVS flash of the device without encryption (like the WiFi password in `secrets.h`).
  Enable ESP32 flash encryption if the device can be physically accessed by others.
- At most 3 simultaneous TLS connections (each needs about 40 kB of heap). The firmware upload on the page sends the
  .bin file directly (shows progress) and takes about a minute.

## Firmware updates over WiFi (OTA)

Two ways, both available once the device runs a firmware with OTA support and the `default_8MB.csv`
partition table (set in `platformio.ini`). **The first flash of this version must be done over USB.**

1. **Web page:** open the device page, section *Firmware update*, choose `firmware.bin`
   (`.pio/build/opentherm_s3/firmware.bin`) and press *Upload and restart*.
2. **PlatformIO:** `pio run -e opentherm_s3_ota -t upload` (uploads to `knx-ot-bridge.local`; edit
   `upload_port` for an IP address).

Notes:

- If `WEB_PASS` in `secrets.h` is set, it is required for the web upload (user `admin`) and is also the
  ArduinoOTA password. For PlatformIO copy `platformio_override.example.ini` to `platformio_override.ini`
  (git-ignored) and put the same password in `upload_flags = --auth=...`. **With an empty `WEB_PASS` anyone on
  your LAN can replace the firmware**, so set a password.
- During an update the main loop is blocked: the OpenTherm heartbeat and the KNX tunnel stop for a moment,
  and heating pauses. Update when no heat is needed. A failed upload leaves the old firmware running; a
  firmware that crashes at boot has to be reflashed over USB.
- Settings (NVS) are kept across updates.

## Configuring the B.IQ RTR (ETS)

Communication objects of control circuit 1 (names from the B.IQ technical documentation):

| Object | Name | DPT | Link to |
|---|---|---|---|
| 42 | Heating (1st control circuit) — continuous | 5.001 | *control value* group address |
| 23 | Actual temperature | 9.001 | *actual room temperature* group address |
| 50 | Set value temperature | 9.001 | *desired room temperature* group address |

Parameters (branch "room temperature regulator function"):

- "type of heating control" = **Continuous PI control**
- "automatic transmission at modification by…" a small threshold, and "cycle time for automatic transmission…"
  **≤ 10 min** (e.g. 5 min) — this is the heartbeat; the bridge switches heating off after the timeout.
- Output not inverted.
- Room temperature and set value: send on change (e.g. 0.2 K / 0.5 K) and cyclically (e.g. 5–10 min).
- Calibrate the internal sensor against a reference thermometer ("adjustment internal sensor…").

Do not use the same group address for the B.IQ "Heating indication" (object 37) and the bridge's
"heating active" feedback; they mean different things (controller demand vs. heat pump state).

## Outdoor temperature and shadow controller (experimental, v0.3)

**Outdoor temperature.** The bridge reads it from the heat pump (OpenTherm ID 27, about once a minute). If the
heat pump does not provide it, set an optional KNX group address ("Outdoor temperature", DPT 9.001) instead.

**Shadow controller.** An internal room controller that runs *alongside* the B.IQ control value and only
**logs** what it would do (`SHADOW:` lines and a row on the web page). It never sends anything to the heat pump.
It combines:
- a **heating curve** (flow temperature at two outdoor temperatures) as the base,
- a slow **room trim** (P + I with anti-windup: the integral only accumulates while demand is on),
- **predictive demand**: demand goes off when the predicted room temperature (current value + trend x horizon)
  reaches the setpoint, which accounts for the heat that is still stored in a floor,
- **minimum on/off times**, so the compressor runs long and at low speed instead of cycling.

Compare the `SHADOW:` lines with the actual behaviour for a few days before trusting it. A control mode that
lets it drive the heat pump is planned, not part of this version.

**OpenTherm scan.** One minute after boot the bridge reads a list of standard read-only data IDs (starts counters,
running hours, modulation, pressure, bounds, product type, ...) one per second and logs the result as `OT SCAN:`
lines, ending with a summary of the supported IDs. This only reads, it never writes. Switch it off with
"OT scan after boot" in the Logging section.

## Logging

Everything is logged to the serial console and optionally via **syslog (UDP, RFC 3164)**. A status line every minute
shows WiFi RSSI, KNX/OpenTherm state, control value and counters. Example rsyslog setup:

```
# /etc/rsyslog.d/30-knx-ot.conf
module(load="imudp")
input(type="imudp" port="514")
if $programname == 'knx-ot' then /var/log/knx-ot.log
& stop
```

## Safety

- This project can start a heat pump. Test with the heat pump's own protections active and do not rely on this
  firmware as the only safety mechanism.
- A wrong OpenTherm pin setting cannot be corrected from the web page if the device crashes at boot; erase the
  flash (`pio run -t erase`) and reflash.
- No warranty; see the [LICENSE](LICENSE).

## Known limitations

- Only OpenTherm master mode, single KNX tunnel, DPT 1.001/5.001/9.001 only.
- OpenTherm library warnings (`B000` deprecated, `volatile++`) come from the library, not from this project.
- The web page is not encrypted.

## Licence

[MIT](LICENSE). The OpenTherm library used as a dependency is also MIT licensed (© Ihor Melnyk).
