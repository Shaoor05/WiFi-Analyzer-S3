# ESP32-S3 Visual Wi-Fi Channel & Packet Analyzer

A student-friendly, zero-install **2.4 GHz Wi-Fi Channel & Packet Analyzer** built with an **ESP32-S3** and a single-file **Web Serial + Chart.js** browser dashboard.

The ESP32-S3 sweeps 2.4 GHz Wi-Fi **Channels 1–13** (120 ms per channel) in promiscuous sniffer mode (`WIFI_MODE_NULL`), counts 802.11 frames, measures RSSI, and parses 802.11 Beacon frames (`0x80`) to stream live JSON telemetry over USB Serial to your PC screen.

![ESP32-S3 Wi-Fi Analyzer Dashboard](assets/dashboard-preview.jpg)

---

## Project Structure

```text
├── assets/
│   └── dashboard-preview.jpg      # Live dashboard screenshot
├── firmware/
│   └── wifi_analyzer_s3/
│       └── wifi_analyzer_s3.ino   # ESP32-S3 Arduino firmware (Arduino-ESP32 v3.x / v4.x)
├── dashboard/
│   └── index.html                 # Zero-install Web Serial + Chart.js dashboard
└── README.md                      # Student setup & usage guide
```

---

## Part 1: Arduino IDE Setup & Flashing (ESP32-S3)

### 1. Install the ESP32 Board Package
1. Open **Arduino IDE** (v2.x recommended).
2. Go to **File → Preferences** and add the Espressif Boards Manager URL if not already present:
   ```text
   https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```
3. Open **Tools → Board → Boards Manager...**, search for **`esp32`** by Espressif Systems, and install **v3.x** (or v4.x).

### 2. Configure Board Settings for Native USB Serial
Open `firmware/wifi_analyzer_s3/wifi_analyzer_s3.ino` in Arduino IDE, then configure **Tools**:
- **Board:** `ESP32S3 Dev Module` (or your specific ESP32-S3 board)
- **USB CDC On Boot:** **`Enabled`** *(Critical! Required for `Serial` output over the native ESP32-S3 USB port)*
- **USB Mode:** `Hardware CDC and JTAG`
- **Upload Mode:** `UART0 / Hardware CDC` (or `USB-OTG CDC` depending on your board's USB port)
- **Port:** Select the COM / `/dev/ttyACM*` port for your ESP32-S3

> **Tip:** Many ESP32-S3 boards have two USB-C ports (`USB` and `UART`/`COM`). Plug into the **`USB`** (native USB) port when using `USB CDC On Boot: Enabled`.

### 3. Flash the Firmware
1. Click **Verify (✓)** to compile and confirm zero errors.
2. Click **Upload (→)** to flash the ESP32-S3.
   - If the upload fails to connect, hold the **BOOT** button, tap **RESET**, and release **BOOT** to enter bootloader mode, then click **Upload**.
3. *(Optional)* Open **Tools → Serial Monitor** at **115200 baud** to verify you see one JSON line every ~1.56 seconds:
   ```json
   {"channels":[{"ch":1,"pkts":42,"rssi":-58},...],"aps":[{"ssid":"MyWiFi","bssid":"AA:BB:CC:DD:EE:FF","ch":6,"rssi":-52},...]}
   ```
   **Close the Serial Monitor** before opening the web dashboard (only one app can hold the serial port at a time).

---

## Part 2: Opening the PC Dashboard

No Python, Node.js, or backend server is required.

1. Open **`dashboard/index.html`** directly in **Google Chrome** or **Microsoft Edge** (Web Serial API requires a Chromium-based browser).
2. To preview the UI without hardware, click **Demo Mode (Simulated Data)**.
3. To view live RF data from your ESP32-S3:
   - Click **Connect ESP32-S3 (USB Serial)**.
   - Select your ESP32-S3 port in the browser popup and click **Connect**.
4. Use the dashboard panels to analyze your Wi-Fi environment:
   - **2.4 GHz Channel Traffic (Ch 1–13):** Live 802.11 frame counts per 120 ms dwell.
   - **Channel Signal Congestion (Ch 1–13):** Average RSSI mapped to signal percentage (emerald = clean, amber = moderate, red = crowded).
   - **Detected Access Points Table:** Click any column header (`SSID`, `BSSID`, `Channel`, `RSSI`, `Signal`) to sort live Beacon results.

---

## Troubleshooting

- **"Web Serial API is not supported" banner:** Use Google Chrome or Microsoft Edge on desktop (Firefox and Safari do not support Web Serial).
- **Port fails to open / "Access denied":** Make sure Arduino IDE's **Serial Monitor** or **Serial Plotter** is closed.
- **No data appears after connecting:** Confirm **Tools → USB CDC On Boot** is set to **Enabled** and re-upload the sketch, then press the board's **RESET** button.
