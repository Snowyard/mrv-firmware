# ARCHIVED — ESP32 proof-of-concept (Sept 2026)

> **Not the current firmware.** The project uses the Arduino Opta: see `../../Opta_Voltmeter/`.
> This sketch was the Step 2 prototype on an ESP32 dev board (own Wi-Fi + HMI page + WebSocket, simulated data only).
> Kept for design history and as a reference for the WebSocket multi-viewer upgrade.

# EVR Remote Voltmeter — ESP32 prototype firmware (rev 0.1)

Step 2 of the working-backwards plan: a real ESP32 hosting its own Wi-Fi, serving the HMI, and pushing (simulated) channel data over a WebSocket. Replace `readChannels()` when the ADC exists and nothing else changes.

```
ESP32_Prototype/
├── ESP32_Prototype.ino     the sketch
├── index_html.h          the HMI page, gzipped, as a byte array (generated)
├── tools/make_index_h.py regenerates index_html.h from the HMI .html
└── README.md             this file
```

---

## 1. Identify your board

Look at the metal can on the module. It will say one of:

| Marking on the can | Board to pick in Arduino IDE |
|---|---|
| `ESP32-WROOM-32` / `ESP32-WROVER` | **ESP32 Dev Module** |
| `ESP32-S3-WROOM-1` | **ESP32S3 Dev Module** |
| `ESP32-C3` | **ESP32C3 Dev Module** |

Anything with "ESP32" on it and a USB port will work. If the can has an **IPEX/U.FL** connector next to it (a tiny gold circle), keep that board — it's the one we want for the antenna test later.

## 2. Arduino IDE setup (once)

1. Install **Arduino IDE 2.x** from arduino.cc.
2. *File → Preferences → Additional boards manager URLs*, add:
   `https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json`
3. *Tools → Board → Boards Manager*, search **esp32**, install **"esp32 by Espressif Systems"** (3.x).
4. *Tools → Manage Libraries*, install:
   - **ESP Async WebServer** by *ESP32Async*
   - **Async TCP** by *ESP32Async*
   (If the IDE offers to install dependencies, say yes.)
   Verified compiling with esp32 core 3.3.11, ESP Async WebServer 3.12.1, Async TCP 3.5.0 — for both "ESP32 Dev Module" and "ESP32S3 Dev Module".
5. Plug the board in over USB. If no port appears on macOS, install the **CP210x** or **CH340** USB driver (whichever chip is next to the USB connector), then unplug/replug.

## 3. Build and flash

1. Open `ESP32_Prototype.ino`.
2. *Tools → Board* → the board from step 1. *Tools → Port* → the `/dev/cu.usbserial…` or `/dev/cu.usbmodem…` entry.
3. For **ESP32-S3** boards only: *Tools → USB CDC On Boot → Enabled* (so Serial Monitor works).
4. Click **Upload** (→). If it hangs on "Connecting…", hold the **BOOT** button on the board until it starts writing.
5. *Tools → Serial Monitor*, 115200 baud. You should see:
   ```
   EVR Remote Voltmeter — firmware 0.1.0-sim
   [wifi] AP "EVR-Voltmeter" up at 192.168.4.1
   [mdns] http://voltmeter.local
   [http] server started
   ```

## 4. Acceptance test (this is Step 2's definition of done)

1. On your phone, join Wi-Fi **EVR-Voltmeter**, password **voltmeter1**.
2. The HMI should pop up on its own (captive portal). If it doesn't, open a browser and go to **http://192.168.4.1** (or **http://voltmeter.local**).
3. The pill in the header must read **LIVE · 5.0 Hz** — not SIMULATED. All eight tiles update.
4. In Serial Monitor, type `f` + Enter → a random channel shows FUSE / OVER / a dropout within a second.
5. **The test that matters:** pull the USB cable. Within 2 seconds every tile must grey out and the **LINK LOST** banner must appear. Plug it back in; the page reconnects on its own.
6. Type `s` + Enter → the unit stops sending for 3 s. The page must show LINK LOST, then recover.

Pass all six and Step 2 is done. Then do the range test (metal box, lid closed, walk away; note where the WebSocket drops).

## 5. Updating the HMI

Edit the HMI `.html`, then from this folder:

```bash
python3 tools/make_index_h.py "../../Remote Voltmeter HMI v0.3.html"
```

and re-upload the sketch. The page is stored gzipped (~10 KB) in the ESP32's flash.

## 6. What to change when the ADC arrives (Step 3)

Only `readChannels()`. Read each channel from the ADC, apply per-channel gain/offset, fill `ch[i].v`, set `ch[i].f` for faults (fuse open / over-range / ADC not responding), and leave `simTick()` behind. The JSON, the WebSocket, and the page stay exactly as they are.

## Troubleshooting

- **Page loads but pill says SIMULATED** — you opened the file from disk or from Vercel, not from the unit. Use http://192.168.4.1.
- **Captive portal doesn't pop** — some phones only probe once; open the browser manually. Android may show "no internet, stay connected?" — say yes.
- **Compile error mentioning `AsyncWebServer` or `AsyncTCP`** — the wrong fork of the library is installed. Remove any other "ESPAsyncWebServer" / "AsyncTCP" variants and install the two by *ESP32Async*.
- **Phone connects, page never loads** — check Serial Monitor for `[ws] client connected`; if it never appears the phone hasn't reached the unit. Forget the network and rejoin.
- **Weak range** — expected with the on-board antenna inside metal. That's what the range test is for.
