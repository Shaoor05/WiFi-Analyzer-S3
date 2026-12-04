/**
 * ESP32-S3 Visual Wi-Fi Channel & Packet Analyzer
 * ================================================
 * Target Board : ESP32-S3 (Native USB CDC Serial @ 115200 baud)
 * Arduino Core : Arduino-ESP32 v3.x / v4.x (ESP-IDF v5.x)
 *
 * Description:
 *   Sweeps 2.4 GHz Wi-Fi channels 1 through 13 (120 ms per channel) in
 *   promiscuous (sniffer) mode using WIFI_MODE_NULL. Counts all 802.11
 *   frames, accumulates RSSI per channel, and extracts SSID, BSSID, channel,
 *   and RSSI from 802.11 Beacon frames (management subtype 0x80).
 *
 *   After each complete 13-channel sweep, emits one newline-delimited JSON
 *   object over USB Serial for the browser-based Web Serial dashboard.
 */

#include <Arduino.h>
#include <WiFi.h>
#include "esp_wifi.h"

// ---------------------------------------------------------------------------
// Configuration Constants
// ---------------------------------------------------------------------------
static constexpr uint32_t SERIAL_BAUD       = 115200;
static constexpr uint8_t  MIN_CHANNEL       = 1;
static constexpr uint8_t  MAX_CHANNEL       = 13;
static constexpr uint32_t DWELL_TIME_MS     = 120;   // 120 ms per channel
static constexpr size_t   MAX_APS           = 25;    // Fixed-size AP table
static constexpr size_t   AP_SSID_MAX_LEN      = 32;    // IEEE 802.11 max SSID

// 802.11 Management Beacon Frame constants
static constexpr uint8_t  FRAME_SUBTYPE_BEACON = 0x80;
static constexpr size_t   BEACON_MIN_LEN       = 36; // 24B MAC hdr + 12B fixed params
static constexpr size_t   BEACON_BSSID_OFFSET  = 16; // Addr3 in 802.11 mgmt header
static constexpr size_t   BEACON_IE_OFFSET     = 36; // Start of Tagged Parameters

// ---------------------------------------------------------------------------
// Data Structures
// ---------------------------------------------------------------------------
struct ChannelStats {
  uint32_t pkts;
  int32_t  rssiSum;
};

struct AccessPoint {
  bool    valid;
  uint8_t bssid[6];
  uint8_t ch;
  int8_t  rssi;
  char    ssid[AP_SSID_MAX_LEN + 1];
};

// ---------------------------------------------------------------------------
// Shared State (Protected by FreeRTOS Spinlock for IRAM_ATTR Callback Safety)
// ---------------------------------------------------------------------------
static portMUX_TYPE g_dataMux = portMUX_INITIALIZER_UNLOCKED;

static volatile uint8_t g_currentChannel = MIN_CHANNEL;
static ChannelStats     g_channels[MAX_CHANNEL + 1]; // 1-indexed (1..13)
static AccessPoint      g_aps[MAX_APS];
static size_t           g_apCount = 0;

// ---------------------------------------------------------------------------
// Helper: Upsert an AP into the fixed-size table (called inside critical section)
// ---------------------------------------------------------------------------
static void IRAM_ATTR upsertAccessPoint(const uint8_t *bssid, uint8_t ch, int8_t rssi,
                                        const uint8_t *ssidBytes, uint8_t ssidLen) {
  // 1. Check if this BSSID already exists in the table
  for (size_t i = 0; i < g_apCount; i++) {
    bool match = true;
    for (int b = 0; b < 6; b++) {
      if (g_aps[i].bssid[b] != bssid[b]) {
        match = false;
        break;
      }
    }
    if (match) {
      g_aps[i].rssi = rssi;
      g_aps[i].ch   = ch;
      if (ssidLen > 0) {
        uint8_t copyLen = (ssidLen > AP_SSID_MAX_LEN) ? AP_SSID_MAX_LEN : ssidLen;
        for (uint8_t k = 0; k < copyLen; k++) {
          g_aps[i].ssid[k] = static_cast<char>(ssidBytes[k]);
        }
        g_aps[i].ssid[copyLen] = '\0';
      }
      return;
    }
  }

  // 2. Insert new AP if space remains
  if (g_apCount < MAX_APS) {
    AccessPoint &ap = g_aps[g_apCount];
    ap.valid = true;
    for (int b = 0; b < 6; b++) {
      ap.bssid[b] = bssid[b];
    }
    ap.ch   = ch;
    ap.rssi = rssi;

    if (ssidLen > 0) {
      uint8_t copyLen = (ssidLen > AP_SSID_MAX_LEN) ? AP_SSID_MAX_LEN : ssidLen;
      for (uint8_t k = 0; k < copyLen; k++) {
        ap.ssid[k] = static_cast<char>(ssidBytes[k]);
      }
      ap.ssid[copyLen] = '\0';
    } else {
      // Hidden SSID (0-length Tag 0)
      ap.ssid[0] = '\0';
    }
    g_apCount++;
  }
}

// ---------------------------------------------------------------------------
// Promiscuous Mode RX Callback (Runs in Wi-Fi driver context, IRAM-safe)
// ---------------------------------------------------------------------------
static void IRAM_ATTR wifiPromiscuousCallback(void *buf, wifi_promiscuous_pkt_type_t type) {
  if (buf == nullptr) {
    return;
  }

  const wifi_promiscuous_pkt_t *pkt = static_cast<const wifi_promiscuous_pkt_t *>(buf);
  const uint8_t *payload = pkt->payload;
  const uint16_t sigLen  = pkt->rx_ctrl.sig_len;
  const int8_t   rssi    = pkt->rx_ctrl.rssi;
  const uint8_t  ch      = g_currentChannel;

  if (ch < MIN_CHANNEL || ch > MAX_CHANNEL) {
    return;
  }

  // Parse Beacon frames (Management type + Beacon subtype 0x80) before locking
  bool isBeacon = false;
  uint8_t apChannel = ch;
  const uint8_t *bssidPtr = nullptr;
  const uint8_t *ssidPtr  = nullptr;
  uint8_t ssidLen = 0;

  if (type == WIFI_PKT_MGMT && sigLen >= BEACON_MIN_LEN) {
    // Frame Control byte 0: bits [3:2] = Type (00 Mgmt), bits [7:4] = Subtype (1000 Beacon)
    if ((payload[0] & 0xFC) == FRAME_SUBTYPE_BEACON) {
      isBeacon = true;
      bssidPtr = payload + BEACON_BSSID_OFFSET;

      // Walk Information Elements (Tagged Parameters) starting at byte 36
      // Exclude 4-byte trailing FCS if present in sigLen
      size_t maxOffset = (sigLen > 4) ? (sigLen - 4) : sigLen;
      size_t offset = BEACON_IE_OFFSET;

      while (offset + 2 <= maxOffset) {
        uint8_t tag    = payload[offset];
        uint8_t tagLen = payload[offset + 1];

        if (offset + 2 + tagLen > maxOffset) {
          break; // Malformed or truncated IE
        }

        if (tag == 0x00) { // SSID Parameter Set
          ssidPtr = payload + offset + 2;
          ssidLen = tagLen;
        } else if (tag == 0x03 && tagLen == 1) { // DS Parameter Set (true channel)
          uint8_t dsChan = payload[offset + 2];
          if (dsChan >= MIN_CHANNEL && dsChan <= MAX_CHANNEL) {
            apChannel = dsChan;
          }
        }

        offset += 2 + tagLen;
      }
    }
  }

  // Update shared statistics atomically
  portENTER_CRITICAL(&g_dataMux);
  g_channels[ch].pkts++;
  g_channels[ch].rssiSum += rssi;

  if (isBeacon && bssidPtr != nullptr) {
    upsertAccessPoint(bssidPtr, apChannel, rssi, ssidPtr, ssidLen);
  }
  portEXIT_CRITICAL(&g_dataMux);
}

// ---------------------------------------------------------------------------
// JSON Serialization Helpers (Run safely in main loop())
// ---------------------------------------------------------------------------
static void printJsonEscapedString(const char *str) {
  if (str[0] == '\0') {
    Serial.print("<Hidden>");
    return;
  }

  for (size_t i = 0; str[i] != '\0'; i++) {
    uint8_t c = static_cast<uint8_t>(str[i]);
    if (c == '"') {
      Serial.print("\\\"");
    } else if (c == '\\') {
      Serial.print("\\\\");
    } else if (c >= 0x20 && c <= 0x7E) {
      Serial.write(c);
    } else {
      Serial.print('?'); // Replace non-printable / non-ASCII bytes
    }
  }
}

static void emitSweepJson(const ChannelStats snapshotCh[], const AccessPoint snapshotAps[], size_t apCount) {
  Serial.print("{\"channels\":[");
  for (uint8_t ch = MIN_CHANNEL; ch <= MAX_CHANNEL; ch++) {
    int avgRssi = (snapshotCh[ch].pkts > 0)
                      ? static_cast<int>(snapshotCh[ch].rssiSum / static_cast<int32_t>(snapshotCh[ch].pkts))
                      : -100;

    if (ch > MIN_CHANNEL) {
      Serial.print(',');
    }
    Serial.printf("{\"ch\":%u,\"pkts\":%lu,\"rssi\":%d}",
                  ch,
                  static_cast<unsigned long>(snapshotCh[ch].pkts),
                  avgRssi);
  }

  Serial.print("],\"aps\":[");
  for (size_t i = 0; i < apCount; i++) {
    if (i > 0) {
      Serial.print(',');
    }
    const AccessPoint &ap = snapshotAps[i];
    Serial.print("{\"ssid\":\"");
    printJsonEscapedString(ap.ssid);
    Serial.printf("\",\"bssid\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"ch\":%u,\"rssi\":%d}",
                  ap.bssid[0], ap.bssid[1], ap.bssid[2],
                  ap.bssid[3], ap.bssid[4], ap.bssid[5],
                  ap.ch, ap.rssi);
  }
  Serial.println("]}");
}

// ---------------------------------------------------------------------------
// Arduino Setup & Main Sweep Loop
// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(SERIAL_BAUD);

  // Allow native USB CDC up to 2 seconds to enumerate without blocking headless runs
  uint32_t usbWaitStart = millis();
  while (!Serial && (millis() - usbWaitStart < 2000)) {
    delay(10);
  }

  // Initialize Wi-Fi driver via WiFi.h, then switch to WIFI_MODE_NULL
  // (keeps radio active for promiscuous sniffing without STA/AP associations)
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_mode(WIFI_MODE_NULL);

  // Capture Management, Data, and Control frames for complete channel traffic visibility
  wifi_promiscuous_filter_t filter = {};
  filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT |
                       WIFI_PROMIS_FILTER_MASK_DATA |
                       WIFI_PROMIS_FILTER_MASK_CTRL;
  esp_wifi_set_promiscuous_filter(&filter);

  esp_wifi_set_promiscuous_rx_cb(&wifiPromiscuousCallback);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(MIN_CHANNEL, WIFI_SECOND_CHAN_NONE);
}

void loop() {
  // 1. Sweep across Channels 1..13, dwelling 120 ms per channel
  for (uint8_t ch = MIN_CHANNEL; ch <= MAX_CHANNEL; ch++) {
    g_currentChannel = ch;
    esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
    delay(DWELL_TIME_MS);
  }

  // 2. Snapshot and reset shared buffers atomically
  ChannelStats snapshotCh[MAX_CHANNEL + 1];
  AccessPoint  snapshotAps[MAX_APS];
  size_t       snapshotApCount = 0;

  portENTER_CRITICAL(&g_dataMux);
  for (uint8_t ch = MIN_CHANNEL; ch <= MAX_CHANNEL; ch++) {
    snapshotCh[ch]      = g_channels[ch];
    g_channels[ch].pkts = 0;
    g_channels[ch].rssiSum = 0;
  }
  snapshotApCount = g_apCount;
  for (size_t i = 0; i < snapshotApCount; i++) {
    snapshotAps[i] = g_aps[i];
  }
  g_apCount = 0;
  portEXIT_CRITICAL(&g_dataMux);

  // 3. Emit single newline-delimited JSON line over USB Serial
  emitSweepJson(snapshotCh, snapshotAps, snapshotApCount);
}
