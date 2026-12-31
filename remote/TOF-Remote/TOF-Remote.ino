/*
 * TOF-Remote.ino  -  Padel scoreboard remote using a VL53L0X ToF sensor as the "button"
 * ESP32-C6 (e.g. Remote 1 MAC 10:BD:A3:A6:1F:B4) + VL53L0X ("VL53L0X V2 / V438" breakout)
 *
 * Fixed-position court remote (does not move when players change sides):
 *   REMOTE_SIDE 1 = Left side  (starts BLUE, swaps to RED when scoreboard swaps sides)
 *   REMOTE_SIDE 2 = Right side (starts RED,  swaps to BLUE when scoreboard swaps sides)
 *
 * Protocol (v1.1 ESP-NOW + side-color sync):
 *   struct Message { uint8_t cmd; uint8_t team; uint8_t data; }   (3 bytes, unencrypted)
 *   Remote -> Board:
 *     msg.team is always REMOTE_SIDE (physical side: 1 = Left, 2 = Right).
 *     The scoreboard maps that physical side to whichever team is currently on that side.
 *     cmd 0   = score
 *     cmd 1   = undo
 *     cmd 99  = reset
 *     cmd 100 = battery (sent on boot/wake; also prompts scoreboard to sync side color)
 *     cmd 101 = sleep   (sent right before entering deep sleep)
 *     cmd 102 = toggle deathmatch
 *   Board -> Remote:
 *     cmd 110 = side-color sync (team = 0 for broadcast or REMOTE_SIDE; data = 0 normal, 1 swapped)
 *
 * Racket gestures (defaults):
 *   held 0.5 s .. < 3 s, removed         -> SCORE       -> cmd 0
 *   held 3 s .. < 5 s, removed           -> UNDO        -> cmd 1
 *   held 5 s .. 8 s, removed             -> CLEAR       -> cmd 99
 *   held < 500 ms                        -> nothing
 *   held > 8 s                           -> PARKED (inactive): blinks amber briefly, then enters
 *                                           power-save deep sleep until the racket is removed
 *
 * Power-save deep sleep (hardware wake via VL53L0X GPIO1 -> ESP32-C6 GPIO3 EXT1 active-low):
 *   - After 5 minutes idle (no presence/gesture) -> VL53L0X Level-Low (< PRESENT_ON_MM) wake
 *   - After parked (> 8 s + 2.5 s amber blink)   -> VL53L0X Level-High (> PRESENT_OFF_MM) wake
 *   - Current side color (BLUE/RED) is preserved in RTC memory across deep sleep.
 *
 * WS2812 LED (GPIO 21):
 *   Idle:         smoothly breathes the current scoreboard side color (Remote 1 starts BLUE)
 *   Gesture mark: crisp white flashes (1x score, 2x undo, 3x clear)
 *   Sent:         brief full-brightness team-color confirmation flash
 *   Parked:       blinks amber 500 ms on / 500 ms off briefly before deep sleep
 *
 * Status LED (GPIO 15, active-high): keeps original flash / inactive blink behaviour.
 *
 * Wiring: VIN->3V3, GND->GND, SDA->GPIO6, SCL->GPIO7, XSHUT->GPIO4, GPIO1->GPIO3, WSLED->GPIO21.
 * Build:  arduino-cli compile --fqbn esp32:esp32:esp32c6:CDCOnBoot=cdc TOF-Remote
 */

#include <Wire.h>
#include <VL53L0X.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <Adafruit_NeoPixel.h>
#include <math.h>

// ---------------- Identity ----------------
// Override with -DREMOTE_SIDE=2 when compiling Remote 2 (starts RED).
#ifndef REMOTE_SIDE
#define REMOTE_SIDE        1      // 1 = Left (starts BLUE), 2 = Right (starts RED)
#endif
#define TEAM               REMOTE_SIDE
#define SPOOF_BLUE_MAC     0      // 1 = set STA MAC to the real Blue remote (not needed)
static const uint8_t BLUE_MAC[6] = {0xFC, 0x01, 0x2C, 0xEE, 0x34, 0x04};

// Target scoreboard: v1.1 board FC:01:2C:EB:E9:AC
#define SCOREBOARD_MAC_0   0xFC
#define SCOREBOARD_MAC_1   0x01
#define SCOREBOARD_MAC_2   0x2C
#define SCOREBOARD_MAC_3   0xEB
#define SCOREBOARD_MAC_4   0xE9
#define SCOREBOARD_MAC_5   0xAC
#define ESPNOW_CHANNEL     1      // WiFi channel the scoreboard reported at boot
static uint8_t scoreboardAddress[6] = {SCOREBOARD_MAC_0, SCOREBOARD_MAC_1, SCOREBOARD_MAC_2,
                                      SCOREBOARD_MAC_3, SCOREBOARD_MAC_4, SCOREBOARD_MAC_5};

// ---------------- Command mapping ----------------
#define CMD_SCORE          0
#define CMD_UNDO           1
#define CMD_RESET          99
#define CMD_BATTERY        100
#define CMD_SLEEP          101
#define CMD_DEATHMATCH     102
#define CMD_SET_SIDE_COLOR 110    // Board -> Remote: data 0 = normal, 1 = swapped
#define SCORE_CMD          CMD_SCORE   // held SHORT_MS .. < UNDO_MS, sent on removal
#define UNDO_CMD           CMD_UNDO    // held UNDO_MS .. < CLEAR_MS, sent on removal
#define CLEAR_CMD          CMD_RESET   // held CLEAR_MS .. INACTIVE_MS, sent on removal
#define SEND_BATTERY_ON_BOOT 1         // cmd 100 at boot/wake (marks awake & requests side sync)

// ---------------- Gesture timing ----------------
#define SHORT_MS           500    // score from here
#define UNDO_MS            3000   // undo from here
#define CLEAR_MS           5000   // clear/reset from here
#define FLASH_ON_MS        100
#define FLASH_OFF_MS       100
#define SCORE_FLASHES      1
#define UNDO_FLASHES       2
#define CLEAR_FLASHES      3
#define INACTIVE_MS        8000   // held longer than this = racket parked, not a press
#define BLINK_INACTIVE_MS  500    // inactive blink: 500 ms on / 500 ms off
#define CONFIRM_FLASH_MS   180    // brief bright team-color flash when command sent

// ---------------- Power-save sleep ----------------
#define IDLE_SLEEP_MS         (5UL * 60UL * 1000UL) // 5 minutes idle -> deep sleep
#define PARKED_SLEEP_DELAY_MS 2500UL                // amber blink duration after parked -> deep sleep
#define SLEEP_RANGE_PERIOD_MS 250                   // low-power VL53L0X continuous period during sleep
#define PARKED_POLL_US        (2000000ULL)          // 2 s silent backup check during PARKED sleep (handles open-air 8190 mm)
#define SLEEP_REASON_NONE     0
#define SLEEP_REASON_IDLE     1
#define SLEEP_REASON_PARKED   2

// ---------------- Pins ----------------
#define PIN_TOF_INT        3      // VL53L0X GPIO1 (active-low open-drain data-ready / threshold wake)
#define PIN_XSHUT          4
#define PIN_SDA            6
#define PIN_SCL            7
#define PIN_LED            15
#define LED_ACTIVE_LOW     0
#define PIN_WSLED          21     // WS2812B single LED

// ---------------- WS2812 breathing ----------------
#define BREATH_PERIOD_MS   2800
#define BREATH_MIN         0.06f
#define BREATH_MAX         0.65f
#define WSLED_UPDATE_MS    20

// ---------------- Sensor ----------------
#define I2C_FREQ_HZ        400000
#define TIMING_BUDGET_US   50000
#define SENSOR_TIMEOUT_MS  200
#define SENSOR_RETRY_MS    2000
#define SENSOR_FAIL_LIMIT  10
#define TOF_INT_FALLBACK_MS 150   // poll anyway if GPIO1 edge missed

// ---------------- Detection window (mm) ----------------
#define MIN_MM             30
#define PRESENT_ON_MM      600
#define PRESENT_OFF_MM     700
#define MAX_VALID_MM       2000

// ---------------- Filtering / debounce ----------------
#define MEDIAN_N           5
#define PRESENT_HOLD_MS    300
#define ABSENT_HOLD_MS     1000
#define PRINT_INTERVAL_MS  1000   // periodic distance line (0 = off)

struct Message { uint8_t cmd; uint8_t team; uint8_t data; };

// Preserved across ESP32-C6 deep sleep
RTC_DATA_ATTR uint8_t rtcDisplayTeam = REMOTE_SIDE;
RTC_DATA_ATTR bool    rtcHasSavedTeam = false;
RTC_DATA_ATTR uint8_t rtcSleepReason = SLEEP_REASON_NONE;

VL53L0X sensor;
Adafruit_NeoPixel wsLed(1, PIN_WSLED, NEO_GRB + NEO_KHZ800);

bool sensorOk = false;
uint32_t lastInitAttempt = 0;
uint8_t consecFails = 0;

volatile bool tofIntFlag = false;
uint32_t lastSampleMs = 0;
uint32_t intSamples = 0;
uint32_t fallbackSamples = 0;

// Current team color displayed on GPIO 21 (1 = BLUE, 2 = RED)
volatile uint8_t displayTeam = REMOTE_SIDE;
volatile bool sideColorChanged = false;
volatile uint8_t lastSyncSwapped = 0;

uint16_t hist[MEDIAN_N];
uint8_t histCount = 0, histIdx = 0;

bool present = false;
bool candidate = false;
uint32_t candidateSince = 0;
bool candidateActive = false;
uint16_t lastFilt = 8191;

uint32_t lastPrint = 0;
uint32_t lastActivityMs = 0;
uint32_t inactiveSince = 0;

// gesture state
bool gestureActive = false;     // a debounced PRESENT period is being timed
uint32_t gestureStart = 0;      // debounced PRESENT time
uint32_t gestureFrozen = 0;     // held time frozen when removal starts
bool gestureFrozenValid = false;
bool shortMarked = false;       // 500 ms reached
bool undoMarked = false;        // 3 s reached (LED feedback only)
bool clearMarked = false;       // 5 s reached (LED feedback only)
bool inactive = false;          // held > INACTIVE_MS: parked, send nothing

// LED flash pattern (non-blocking)
uint8_t flashRemaining = 0;     // flashes left including current
bool flashLedOn = false;
uint32_t flashNext = 0;
uint32_t confirmUntil = 0;
uint32_t lastWsUpdate = 0;

// send result from ESP-NOW callback
volatile int lastSendStatus = -1;  // -1 none, 0 fail, 1 ok
volatile uint32_t sendOk = 0, sendFail = 0;

bool inactiveBlinkOn = false;
static uint32_t inactiveBlinkNext = 0;

void IRAM_ATTR onTofDataReady() {
  tofIntFlag = true;
}

static void wsSetRGB(uint8_t r, uint8_t g, uint8_t b) {
  wsLed.setPixelColor(0, wsLed.Color(r, g, b));
  wsLed.show();
}

static void wsGetTeamRGB(uint8_t team, uint8_t *r, uint8_t *g, uint8_t *b) {
  if (team == 1) {
    *r = 0; *g = 30; *b = 255;    // BLUE (matches Scoreboard team1Color)
  } else {
    *r = 255; *g = 10; *b = 20;   // RED  (matches Scoreboard team2Color)
  }
}

static void wsUpdateNow(bool force) {
  uint32_t now = millis();
  if (!force && (now - lastWsUpdate < WSLED_UPDATE_MS)) return;
  lastWsUpdate = now;

  if (inactive) {
    if (inactiveBlinkOn) wsSetRGB(180, 90, 0);
    else                 wsSetRGB(0, 0, 0);
    return;
  }

  if (flashRemaining > 0) {
    if (flashLedOn) wsSetRGB(255, 255, 255);
    else            wsSetRGB(0, 0, 0);
    return;
  }

  if ((int32_t)(confirmUntil - now) > 0) {
    uint8_t r, g, b;
    wsGetTeamRGB(displayTeam, &r, &g, &b);
    wsSetRGB(r, g, b);
    return;
  }

  // Smooth cosine breathing in the current scoreboard side color
  float phase = (float)(now % BREATH_PERIOD_MS) / (float)BREATH_PERIOD_MS;
  float wave = 0.5f - 0.5f * cosf(phase * 2.0f * 3.14159265f);
  float level = BREATH_MIN + wave * (BREATH_MAX - BREATH_MIN);
  uint8_t r, g, b;
  wsGetTeamRGB(displayTeam, &r, &g, &b);
  wsSetRGB((uint8_t)(r * level), (uint8_t)(g * level), (uint8_t)(b * level));
}

static void ledSet(bool on) {
  digitalWrite(PIN_LED, (on != (bool)LED_ACTIVE_LOW) ? HIGH : LOW);
}

static void ledFlashStart(uint8_t n) {
  flashRemaining = n;
  flashLedOn = true;
  ledSet(true);
  wsUpdateNow(true);
  flashNext = millis() + FLASH_ON_MS;
}

static void ledUpdate() {
  if (inactive) {
    uint32_t t = millis();
    if ((int32_t)(t - inactiveBlinkNext) >= 0) {
      inactiveBlinkOn = !inactiveBlinkOn;
      ledSet(inactiveBlinkOn);
      wsUpdateNow(true);
      inactiveBlinkNext = t + BLINK_INACTIVE_MS;
    }
    return;
  }
  if (flashRemaining) {
    uint32_t now = millis();
    if ((int32_t)(now - flashNext) >= 0) {
      if (flashLedOn) {
        flashLedOn = false;
        ledSet(false);
        flashRemaining--;
        flashNext = now + FLASH_OFF_MS;
      } else {
        flashLedOn = true;
        ledSet(true);
        flashNext = now + FLASH_ON_MS;
      }
      wsUpdateNow(true);
    }
    return;
  }
  wsUpdateNow(false);
}

static uint16_t medianPush(uint16_t v) {
  hist[histIdx] = v;
  histIdx = (histIdx + 1) % MEDIAN_N;
  if (histCount < MEDIAN_N) histCount++;
  uint16_t tmp[MEDIAN_N];
  for (uint8_t i = 0; i < histCount; i++) tmp[i] = hist[i];
  for (uint8_t i = 1; i < histCount; i++) {
    uint16_t k = tmp[i]; int j = i - 1;
    while (j >= 0 && tmp[j] > k) { tmp[j + 1] = tmp[j]; j--; }
    tmp[j + 1] = k;
  }
  return tmp[histCount / 2];
}

static void sensorResetPulse() {
#if PIN_XSHUT >= 0
  pinMode(PIN_XSHUT, OUTPUT);
  digitalWrite(PIN_XSHUT, LOW);
  delay(10);
  digitalWrite(PIN_XSHUT, HIGH);
  delay(10);
#endif
}

static bool sensorStart() {
  sensorResetPulse();
  sensor.setTimeout(SENSOR_TIMEOUT_MS);
  if (!sensor.init()) return false;
  sensor.setMeasurementTimingBudget(TIMING_BUDGET_US);
  // Active mode: GPIO1 fires on every new sample ready (active-low)
  sensor.writeReg(VL53L0X::SYSTEM_INTERRUPT_CONFIG_GPIO, 0x04);
  sensor.writeReg(VL53L0X::SYSTEM_INTERRUPT_CLEAR, 0x01);
  tofIntFlag = false;
  sensor.startContinuous();
  lastSampleMs = millis();
  histCount = 0; histIdx = 0;
  consecFails = 0;
  return true;
}

static const char *cmdName(uint8_t cmd) {
  switch (cmd) {
    case CMD_SCORE: return "score";
    case CMD_UNDO: return "undo";
    case CMD_RESET: return "reset";
    case CMD_BATTERY: return "battery";
    case CMD_SLEEP: return "sleep";
    case CMD_DEATHMATCH: return "deathmatch";
    case CMD_SET_SIDE_COLOR: return "side_color";
    default: return "?";
  }
}

static void onSent(const esp_now_send_info_t *info, esp_now_send_status_t status) {
  (void)info;
  if (status == ESP_NOW_SEND_SUCCESS) { lastSendStatus = 1; sendOk++; }
  else { lastSendStatus = 0; sendFail++; }
}

static void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (!info || !data || len < (int)sizeof(Message)) return;
  if (memcmp(info->src_addr, scoreboardAddress, 6) != 0) return;
  Message msg;
  memcpy(&msg, data, sizeof(msg));
  if (msg.cmd == CMD_SET_SIDE_COLOR) {
    if (msg.team == 0 || msg.team == REMOTE_SIDE) {
      uint8_t swapped = (msg.data != 0) ? 1 : 0;
      uint8_t nextTeam = swapped ? (3 - REMOTE_SIDE) : REMOTE_SIDE;
      if (nextTeam != displayTeam) {
        displayTeam = nextTeam;
        rtcDisplayTeam = nextTeam;
        rtcHasSavedTeam = true;
        lastSyncSwapped = swapped;
        sideColorChanged = true;
      }
    }
  }
}

static void sendMessage(uint8_t cmd, uint8_t team, uint8_t data, const char *why) {
  Message msg = {cmd, team, data};
  lastSendStatus = -1;
  esp_err_t e = esp_now_send(scoreboardAddress, (uint8_t *)&msg, sizeof(msg));
  Serial.printf("[%lu] SEND %s: cmd=%u (%s) side=%u data=%u -> %s\n", (unsigned long)millis(),
                why, cmd, cmdName(cmd), team, data, e == ESP_OK ? "queued" : "esp_now_send ERROR");
  if (cmd == SCORE_CMD || cmd == UNDO_CMD || cmd == CLEAR_CMD) {
    confirmUntil = millis() + CONFIRM_FLASH_MS;
    wsUpdateNow(true);
  }
  uint32_t t0 = millis();
  while (lastSendStatus < 0 && millis() - t0 < 200) { delay(1); ledUpdate(); }
  Serial.printf("[%lu]   delivery: %s\n", (unsigned long)millis(),
                lastSendStatus == 1 ? "OK (acked by scoreboard)" :
                lastSendStatus == 0 ? "FAIL (no ack - scoreboard off/out of range?)" : "no callback");
}

// ST official VL53L0X RAM patch required whenever SYSTEM_THRESH_LOW or SYSTEM_THRESH_HIGH > 255 mm
// (from VL53L0X_CheckAndLoadInterruptSettings / vl53l0x_interrupt_threshold_settings.h).
// Format: { count, reg, val, ... , 0x00 }.
static const uint8_t VL53L0X_INT_THRESH_SETTINGS[] = {
  0x1, 0xff, 0x00, 0x1, 0x80, 0x01, 0x1, 0xff, 0x01, 0x1, 0x00, 0x00,
  0x1, 0xff, 0x01, 0x1, 0x4f, 0x02, 0x1, 0xFF, 0x0E, 0x1, 0x00, 0x03,
  0x1, 0x01, 0x84, 0x1, 0x02, 0x0A, 0x1, 0x03, 0x03, 0x1, 0x04, 0x08,
  0x1, 0x05, 0xC8, 0x1, 0x06, 0x03, 0x1, 0x07, 0x8D, 0x1, 0x08, 0x08,
  0x1, 0x09, 0xC6, 0x1, 0x0A, 0x01, 0x1, 0x0B, 0x02, 0x1, 0x0C, 0x00,
  0x1, 0x0D, 0xD5, 0x1, 0x0E, 0x18, 0x1, 0x0F, 0x12, 0x1, 0x10, 0x01,
  0x1, 0x11, 0x82, 0x1, 0x12, 0x00, 0x1, 0x13, 0xD5, 0x1, 0x14, 0x18,
  0x1, 0x15, 0x13, 0x1, 0x16, 0x03, 0x1, 0x17, 0x86, 0x1, 0x18, 0x0A,
  0x1, 0x19, 0x09, 0x1, 0x1A, 0x08, 0x1, 0x1B, 0xC2, 0x1, 0x1C, 0x03,
  0x1, 0x1D, 0x8F, 0x1, 0x1E, 0x0A, 0x1, 0x1F, 0x06, 0x1, 0x20, 0x01,
  0x1, 0x21, 0x02, 0x1, 0x22, 0x00, 0x1, 0x23, 0xD5, 0x1, 0x24, 0x18,
  0x1, 0x25, 0x22, 0x1, 0x26, 0x01, 0x1, 0x27, 0x82, 0x1, 0x28, 0x00,
  0x1, 0x29, 0xD5, 0x1, 0x2A, 0x18, 0x1, 0x2B, 0x0B, 0x1, 0x2C, 0x28,
  0x1, 0x2D, 0x78, 0x1, 0x2E, 0x28, 0x1, 0x2F, 0x91, 0x1, 0x30, 0x00,
  0x1, 0x31, 0x0B, 0x1, 0x32, 0x00, 0x1, 0x33, 0x0B, 0x1, 0x34, 0x00,
  0x1, 0x35, 0xA1, 0x1, 0x36, 0x00, 0x1, 0x37, 0xA0, 0x1, 0x38, 0x00,
  0x1, 0x39, 0x04, 0x1, 0x3A, 0x28, 0x1, 0x3B, 0x30, 0x1, 0x3C, 0x0C,
  0x1, 0x3D, 0x04, 0x1, 0x3E, 0x0F, 0x1, 0x3F, 0x79, 0x1, 0x40, 0x28,
  0x1, 0x41, 0x1E, 0x1, 0x42, 0x2F, 0x1, 0x43, 0x87, 0x1, 0x44, 0x00,
  0x1, 0x45, 0x0B, 0x1, 0x46, 0x00, 0x1, 0x47, 0x0B, 0x1, 0x48, 0x00,
  0x1, 0x49, 0xA7, 0x1, 0x4A, 0x00, 0x1, 0x4B, 0xA6, 0x1, 0x4C, 0x00,
  0x1, 0x4D, 0x04, 0x1, 0x4E, 0x01, 0x1, 0x4F, 0x00, 0x1, 0x50, 0x00,
  0x1, 0x51, 0x80, 0x1, 0x52, 0x09, 0x1, 0x53, 0x08, 0x1, 0x54, 0x01,
  0x1, 0x55, 0x00, 0x1, 0x56, 0x0F, 0x1, 0x57, 0x79, 0x1, 0x58, 0x09,
  0x1, 0x59, 0x05, 0x1, 0x5A, 0x00, 0x1, 0x5B, 0x60, 0x1, 0x5C, 0x05,
  0x1, 0x5D, 0xD1, 0x1, 0x5E, 0x0C, 0x1, 0x5F, 0x3C, 0x1, 0x60, 0x00,
  0x1, 0x61, 0xD0, 0x1, 0x62, 0x0B, 0x1, 0x63, 0x03, 0x1, 0x64, 0x28,
  0x1, 0x65, 0x10, 0x1, 0x66, 0x2A, 0x1, 0x67, 0x39, 0x1, 0x68, 0x0B,
  0x1, 0x69, 0x02, 0x1, 0x6A, 0x28, 0x1, 0x6B, 0x10, 0x1, 0x6C, 0x2A,
  0x1, 0x6D, 0x61, 0x1, 0x6E, 0x0C, 0x1, 0x6F, 0x00, 0x1, 0x70, 0x0F,
  0x1, 0x71, 0x79, 0x1, 0x72, 0x00, 0x1, 0x73, 0x0B, 0x1, 0x74, 0x00,
  0x1, 0x75, 0x0B, 0x1, 0x76, 0x00, 0x1, 0x77, 0xA1, 0x1, 0x78, 0x00,
  0x1, 0x79, 0xA0, 0x1, 0x7A, 0x00, 0x1, 0x7B, 0x04, 0x1, 0xFF, 0x04,
  0x1, 0x79, 0x1D, 0x1, 0x7B, 0x27, 0x1, 0x96, 0x0E, 0x1, 0x97, 0xFE,
  0x1, 0x98, 0x03, 0x1, 0x99, 0xEF, 0x1, 0x9A, 0x02, 0x1, 0x9B, 0x44,
  0x1, 0x73, 0x07, 0x1, 0x70, 0x01, 0x1, 0xff, 0x01, 0x1, 0x00, 0x01,
  0x1, 0xff, 0x00, 0x00
};

static void vl53l0xLoadInterruptThresholdSettings() {
  size_t i = 0;
  while (VL53L0X_INT_THRESH_SETTINGS[i] != 0) {
    uint8_t n = VL53L0X_INT_THRESH_SETTINGS[i++];
    uint8_t reg = VL53L0X_INT_THRESH_SETTINGS[i++];
    if (n == 1) {
      uint8_t val = VL53L0X_INT_THRESH_SETTINGS[i++];
      sensor.writeReg(reg, val);
    } else {
      i += n;
    }
  }
}

static void armDeepSleepWake(uint8_t reason) {
  // Hold XSHUT HIGH so VL53L0X stays powered & ranging during ESP32-C6 deep sleep
#if PIN_XSHUT >= 0
  pinMode(PIN_XSHUT, OUTPUT);
  digitalWrite(PIN_XSHUT, HIGH);
  gpio_hold_en((gpio_num_t)PIN_XSHUT);
#endif

  // Configure ESP32-C6 LP_IO GPIO 3 for EXT1 active-low wake with internal pull-up
  rtc_gpio_init((gpio_num_t)PIN_TOF_INT);
  rtc_gpio_set_direction((gpio_num_t)PIN_TOF_INT, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_en((gpio_num_t)PIN_TOF_INT);
  rtc_gpio_pulldown_dis((gpio_num_t)PIN_TOF_INT);

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext1_wakeup_io(1ULL << PIN_TOF_INT, ESP_EXT1_WAKEUP_ANY_LOW);

  // In PARKED sleep, also enable a 2 s silent backup timer peek in case removing
  // the racket points into open air (8190 mm / range-fail where Level-High may not fire).
  if (reason == SLEEP_REASON_PARKED) {
    esp_sleep_enable_timer_wakeup(PARKED_POLL_US);
  }
}

// Enter ESP32-C6 deep sleep with VL53L0X hardware threshold interrupt on GPIO1 -> GPIO3
static void enterPowerSave(uint8_t reason) {
  const char *reasonStr = (reason == SLEEP_REASON_PARKED) ? "PARKED" : "IDLE_5MIN";
  Serial.printf("[%lu] Entering power-save deep sleep (%s)...\n", (unsigned long)millis(), reasonStr);

  // Save current side color & sleep reason in RTC memory
  rtcDisplayTeam = displayTeam;
  rtcHasSavedTeam = true;
  rtcSleepReason = reason;

  // Notify scoreboard that this remote is entering sleep (turns battery bar yellow)
  sendMessage(CMD_SLEEP, REMOTE_SIDE, 0, "sleep");

  // Turn off LEDs
  ledSet(false);
  wsSetRGB(0, 0, 0);
  delay(10);

  // Detach active ISR before reconfiguring GPIO3 for EXT1 wake
  detachInterrupt(digitalPinToInterrupt(PIN_TOF_INT));

  // Configure VL53L0X threshold interrupt on GPIO1 (active-low)
  // Note: VL53L0X SYSTEM_THRESH_LOW / SYSTEM_THRESH_HIGH are in units of 2 mm (mm >> 1)
  // and thresholds > 255 mm REQUIRE ST's VL53L0X_INT_THRESH_SETTINGS RAM patch.
  if (sensorOk) {
    sensor.stopContinuous();
    delay(65); // wait > 50 ms timing budget for in-flight measurement to finish

    // Always write BOTH thresholds with LOW < HIGH
    uint16_t threshLow  = (uint16_t)(PRESENT_ON_MM >> 1);
    uint16_t threshHigh = (uint16_t)(PRESENT_OFF_MM >> 1);
    sensor.writeReg16Bit(VL53L0X::SYSTEM_THRESH_LOW, threshLow);
    sensor.writeReg16Bit(VL53L0X::SYSTEM_THRESH_HIGH, threshHigh);

    uint8_t intMode = (reason == SLEEP_REASON_PARKED) ? 0x02 : 0x01; // 0x02 Level High, 0x01 Level Low
    sensor.writeReg(VL53L0X::SYSTEM_INTERRUPT_CONFIG_GPIO, intMode);
    sensor.writeReg(VL53L0X::GPIO_HV_MUX_ACTIVE_HIGH,
                    sensor.readReg(VL53L0X::GPIO_HV_MUX_ACTIVE_HIGH) & ~0x10); // active-low
    sensor.writeReg(VL53L0X::SYSTEM_INTERRUPT_CLEAR, 0x01);

    // Restore stop_variable & set inter-measurement period, then load >255 mm threshold patch & start timed mode
    sensor.startContinuous(SLEEP_RANGE_PERIOD_MS);
    vl53l0xLoadInterruptThresholdSettings();
    sensor.writeReg(VL53L0X::SYSTEM_INTERRUPT_CLEAR, 0x01);
    sensor.writeReg(VL53L0X::SYSRANGE_START, 0x04); // VL53L0X_REG_SYSRANGE_MODE_TIMED
    delay(20);
    if (digitalRead(PIN_TOF_INT) == LOW) {
      sensor.writeReg(VL53L0X::SYSTEM_INTERRUPT_CLEAR, 0x01);
      delay(5);
    }
    Serial.printf("[%lu] VL53L0X wake armed: %s (low=%u mm high=%u mm, patch=loaded, period=%u ms)\n",
                  (unsigned long)millis(),
                  (reason == SLEEP_REASON_PARKED) ? "LEVEL HIGH + 2s peek" : "LEVEL LOW",
                  (unsigned)PRESENT_ON_MM, (unsigned)PRESENT_OFF_MM,
                  (unsigned)SLEEP_RANGE_PERIOD_MS);
    Serial.printf("[%lu] GPIO3 level before sleep: %s\n",
                  (unsigned long)millis(), digitalRead(PIN_TOF_INT) == HIGH ? "HIGH (ready)" : "LOW");
  }

  // Shut down ESP-NOW and Wi-Fi cleanly
  esp_now_deinit();
  WiFi.mode(WIFI_OFF);

  armDeepSleepWake(reason);

  Serial.flush();
  delay(20);
  esp_deep_sleep_start();
}

static uint32_t gestureHeld(uint32_t now) {
  if (gestureFrozenValid) return gestureFrozen;
  return now - gestureStart;
}

static void gestureEnd(const char *reason) {
  if (!gestureActive) return;
  uint32_t held = gestureFrozenValid ? gestureFrozen : (millis() - gestureStart);
  gestureActive = false;
  lastActivityMs = millis();
  if (inactive) {
    inactive = false;
    flashRemaining = 0;
    ledSet(false);
    wsUpdateNow(true);
    Serial.printf("[%lu] %s: held %lu ms (> %d ms) -> INACTIVE ended, nothing sent, back to idle\n",
                  (unsigned long)millis(), reason, (unsigned long)held, INACTIVE_MS);
  } else if (held >= CLEAR_MS) {
    Serial.printf("[%lu] %s: held %lu ms -> CLEAR SCORE\n", (unsigned long)millis(), reason, (unsigned long)held);
    sendMessage(CLEAR_CMD, REMOTE_SIDE, 0, "clear score");
  } else if (held >= UNDO_MS) {
    Serial.printf("[%lu] %s: held %lu ms -> UNDO\n", (unsigned long)millis(), reason, (unsigned long)held);
    sendMessage(UNDO_CMD, REMOTE_SIDE, 0, "undo");
  } else if (held >= SHORT_MS) {
    Serial.printf("[%lu] %s: held %lu ms -> SCORE\n", (unsigned long)millis(), reason, (unsigned long)held);
    sendMessage(SCORE_CMD, REMOTE_SIDE, 0, "score");
  } else {
    Serial.printf("[%lu] %s: held %lu ms (< %d ms) -> ignored\n", (unsigned long)millis(), reason,
                  (unsigned long)held, SHORT_MS);
  }
  gestureFrozenValid = false;
}

static void gestureUpdate() {
  if (!gestureActive) return;
  uint32_t now = millis();
  uint32_t held = gestureHeld(now);
  if (!shortMarked && held >= SHORT_MS) {
    shortMarked = true;
    Serial.printf("[%lu] held %lu ms -> score mark, LED flash x%d\n", (unsigned long)now,
                  (unsigned long)held, SCORE_FLASHES);
    ledFlashStart(SCORE_FLASHES);
  }
  if (!undoMarked && held >= UNDO_MS) {
    undoMarked = true;
    Serial.printf("[%lu] held %lu ms -> undo mark, LED flash x%d (sent on removal)\n", (unsigned long)now,
                  (unsigned long)held, UNDO_FLASHES);
    ledFlashStart(UNDO_FLASHES);
  }
  if (!clearMarked && held >= CLEAR_MS) {
    clearMarked = true;
    Serial.printf("[%lu] held %lu ms -> clear-score mark, LED flash x%d (sent on removal)\n", (unsigned long)now,
                  (unsigned long)held, CLEAR_FLASHES);
    ledFlashStart(CLEAR_FLASHES);
  }
  if (!inactive && held > INACTIVE_MS) {
    inactive = true;
    inactiveSince = now;
    flashRemaining = 0;
    inactiveBlinkOn = true;
    ledSet(true);
    wsUpdateNow(true);
    inactiveBlinkNext = now + BLINK_INACTIVE_MS;
    Serial.printf("[%lu] held %lu ms (> %d ms) -> PARKED: blinking amber %lu ms then power-save\n",
                  (unsigned long)now, (unsigned long)held, INACTIVE_MS, (unsigned long)PARKED_SLEEP_DELAY_MS);
  }
}

void setup() {
  // Release deep-sleep GPIO holds and return LP_IOs to digital GPIO domain
#if PIN_XSHUT >= 0
  gpio_hold_dis((gpio_num_t)PIN_XSHUT);
  rtc_gpio_deinit((gpio_num_t)PIN_XSHUT);
  pinMode(PIN_XSHUT, OUTPUT);
  digitalWrite(PIN_XSHUT, HIGH);
#endif
  gpio_hold_dis((gpio_num_t)PIN_TOF_INT);
  rtc_gpio_deinit((gpio_num_t)PIN_TOF_INT);

  esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();

  // Fast silent peek for PARKED backup timer: stay asleep if racket is still sitting there
  if (wakeCause == ESP_SLEEP_WAKEUP_TIMER && rtcSleepReason == SLEEP_REASON_PARKED) {
    Wire.begin(PIN_SDA, PIN_SCL);
    Wire.setClock(I2C_FREQ_HZ);
    uint16_t raw = sensor.readReg16Bit(VL53L0X::RESULT_RANGE_STATUS + 10);
    sensor.writeReg(VL53L0X::SYSTEM_INTERRUPT_CLEAR, 0x01);
    if (raw >= MIN_MM && raw < PRESENT_OFF_MM) {
      armDeepSleepWake(SLEEP_REASON_PARKED);
      esp_deep_sleep_start();
    }
  }

  bool wokeFromSleep = (wakeCause == ESP_SLEEP_WAKEUP_EXT1 ||
                        (wakeCause == ESP_SLEEP_WAKEUP_TIMER && rtcSleepReason == SLEEP_REASON_PARKED));

  if (wokeFromSleep && rtcHasSavedTeam) {
    displayTeam = rtcDisplayTeam;
  } else {
    displayTeam = REMOTE_SIDE;
    rtcDisplayTeam = REMOTE_SIDE;
    rtcHasSavedTeam = true;
  }

  Serial.begin(115200);
  delay(wokeFromSleep ? 150 : 300);

  pinMode(PIN_LED, OUTPUT);
  ledSet(false);

  wsLed.begin();
  wsLed.setBrightness(255);
  wsUpdateNow(true);

  pinMode(PIN_TOF_INT, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_TOF_INT), onTofDataReady, FALLING);

  Serial.println();
  Serial.printf("=== TOF-Remote: VL53L0X scoreboard remote, SIDE %d (color %s) ===\n",
                REMOTE_SIDE, displayTeam == 1 ? "BLUE" : "RED");
  if (wokeFromSleep) {
    Serial.printf("WAKE: %s (from %s sleep), restored color=%s\n",
                  wakeCause == ESP_SLEEP_WAKEUP_EXT1 ? "EXT1 GPIO3" : "PARKED timer peek",
                  rtcSleepReason == SLEEP_REASON_PARKED ? "PARKED" :
                  rtcSleepReason == SLEEP_REASON_IDLE ? "IDLE" : "unknown",
                  displayTeam == 1 ? "BLUE" : "RED");
  } else {
    Serial.printf("BOOT: cold start (wakeCause=%d)\n", (int)wakeCause);
  }
  rtcSleepReason = SLEEP_REASON_NONE;

  Serial.printf("Pins: SDA=GPIO%d SCL=GPIO%d XSHUT=GPIO%d GPIO1=GPIO%d LED=GPIO%d WSLED=GPIO%d\n",
                PIN_SDA, PIN_SCL, PIN_XSHUT, PIN_TOF_INT, PIN_LED, PIN_WSLED);
  Serial.printf("Power-save: idle %lu s or parked (+%lu ms amber) -> deep sleep, wake on GPIO%d\n",
                (unsigned long)(IDLE_SLEEP_MS / 1000UL), (unsigned long)PARKED_SLEEP_DELAY_MS, PIN_TOF_INT);
  Serial.printf("Gestures (all sent on removal): score %d..<%d ms, undo %d..<%d ms, clear %d..%d ms; > %d ms = park\n",
                SHORT_MS, UNDO_MS, UNDO_MS, CLEAR_MS, CLEAR_MS, INACTIVE_MS, INACTIVE_MS);

#if SPOOF_BLUE_MAC
  esp_err_t me = esp_base_mac_addr_set(BLUE_MAC);
  Serial.printf("MAC spoof to Blue %s\n", me == ESP_OK ? "set" : "FAILED");
#endif

  WiFi.mode(WIFI_STA);
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  Serial.printf("Remote MAC: %s (spoof %s)\n", WiFi.macAddress().c_str(), SPOOF_BLUE_MAC ? "ON" : "off");
  Serial.printf("Scoreboard: %02X:%02X:%02X:%02X:%02X:%02X, WiFi channel %d\n",
                scoreboardAddress[0], scoreboardAddress[1], scoreboardAddress[2],
                scoreboardAddress[3], scoreboardAddress[4], scoreboardAddress[5], WiFi.channel());

  if (esp_now_init() != ESP_OK) Serial.println("ESP-NOW init FAILED");
  else Serial.println("ESP-NOW init OK");
  esp_now_register_send_cb(onSent);
  esp_now_register_recv_cb(onReceive);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, scoreboardAddress, 6);
  peer.channel = ESPNOW_CHANNEL;
  peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) Serial.println("ESP-NOW add_peer FAILED");
  else Serial.println("ESP-NOW peer added (scoreboard)");

#if SEND_BATTERY_ON_BOOT
  sendMessage(CMD_BATTERY, REMOTE_SIDE, 100, wokeFromSleep ? "wake battery" : "boot battery");
#endif

  Wire.begin(PIN_SDA, PIN_SCL, I2C_FREQ_HZ);
  lastInitAttempt = millis() - SENSOR_RETRY_MS;
  lastActivityMs = millis();
  Serial.println("Ready");
}

void loop() {
  uint32_t now = millis();
  ledUpdate();

  if (sideColorChanged) {
    sideColorChanged = false;
    Serial.printf("[%lu] SIDE SYNC: swapped=%u -> WSLED now breathing %s\n",
                  (unsigned long)now, lastSyncSwapped, displayTeam == 1 ? "BLUE" : "RED");
    wsUpdateNow(true);
  }

  // Power-save triggers
  if (sensorOk) {
    if (inactive && (now - inactiveSince >= PARKED_SLEEP_DELAY_MS)) {
      enterPowerSave(SLEEP_REASON_PARKED);
    }
    if (!present && !gestureActive && !candidateActive && (now - lastActivityMs >= IDLE_SLEEP_MS)) {
      enterPowerSave(SLEEP_REASON_IDLE);
    }
  }

  if (!sensorOk) {
    if (now - lastInitAttempt < SENSOR_RETRY_MS) { delay(5); return; }
    lastInitAttempt = now;
    sensorOk = sensorStart();
    if (sensorOk) Serial.println("VL53L0X found and initialised (continuous ranging, GPIO1->GPIO3).");
    else Serial.println("ERROR: VL53L0X not found - check wiring (VIN/GND/SDA/SCL). Retrying...");
    return;
  }

  // Wait non-blockingly for VL53L0X GPIO1 (active-low on GPIO 3), with fallback timeout
  bool gpioReady = tofIntFlag || (digitalRead(PIN_TOF_INT) == LOW);
  bool fallbackDue = (now - lastSampleMs >= TOF_INT_FALLBACK_MS);
  if (!gpioReady && !fallbackDue) {
    gestureUpdate();
    delay(2);
    return;
  }

  tofIntFlag = false;
  if (gpioReady) intSamples++;
  else           fallbackSamples++;

  uint16_t raw = sensor.readRangeContinuousMillimeters();
  lastSampleMs = millis();
  bool timedOut = sensor.timeoutOccurred();
  bool rawValid = !timedOut && raw >= MIN_MM && raw <= MAX_VALID_MM && raw < 8190;

  if (timedOut) {
    if (++consecFails >= SENSOR_FAIL_LIMIT) {
      Serial.println("ERROR: VL53L0X stopped responding - re-initialising.");
      gestureEnd("SENSOR LOST");
      present = false;
      candidateActive = false;
      sensorOk = false;
      lastInitAttempt = millis() - SENSOR_RETRY_MS;
      return;
    }
  } else {
    consecFails = 0;
  }

  uint16_t sample = rawValid ? raw : 8191;
  uint16_t filt = medianPush(sample);
  lastFilt = filt;
  bool filtValid = filt <= MAX_VALID_MM;

  bool rawPresent;
  if (present) rawPresent = filtValid && filt >= MIN_MM && filt <= PRESENT_OFF_MM;
  else         rawPresent = filtValid && filt >= MIN_MM && filt <= PRESENT_ON_MM;

  now = millis();
  if (present || rawPresent || gestureActive) {
    lastActivityMs = now;
  }

  if (rawPresent == present) {
    if (candidateActive && present) {
      candidateActive = false;
      if (gestureFrozenValid) {
        gestureStart = now - gestureFrozen;
        gestureFrozenValid = false;
        Serial.printf("[%lu] racket back before removal confirmed, hold continues\n", (unsigned long)now);
      }
    } else {
      candidateActive = false;
    }
  } else {
    if (!candidateActive || candidate != rawPresent) {
      candidateActive = true;
      candidate = rawPresent;
      candidateSince = now;
      if (present && !rawPresent && gestureActive) {
        gestureFrozen = now - gestureStart;
        gestureFrozenValid = true;
      }
    }
    uint32_t hold = rawPresent ? PRESENT_HOLD_MS : ABSENT_HOLD_MS;
    if (now - candidateSince >= hold) {
      present = rawPresent;
      candidateActive = false;
      if (present) {
        Serial.printf("[%lu] RACKET PRESENT (filtered %u mm)\n", (unsigned long)now, filt);
        gestureActive = true;
        gestureStart = candidateSince;
        gestureFrozenValid = false;
        shortMarked = false;
        undoMarked = false;
        clearMarked = false;
        inactive = false;
      } else {
        Serial.printf("[%lu] RACKET GONE (filtered %s)\n", (unsigned long)now, filtValid ? String(filt).c_str() : "none");
        gestureEnd("removed");
      }
    }
  }

  gestureUpdate();
  ledUpdate();

#if PRINT_INTERVAL_MS > 0
  if (now - lastPrint >= PRINT_INTERVAL_MS) {
    lastPrint = now;
    uint32_t idleRemS = (now - lastActivityMs < IDLE_SLEEP_MS) ? ((IDLE_SLEEP_MS - (now - lastActivityMs)) / 1000UL) : 0;
    Serial.printf("[%lu] raw=", (unsigned long)now);
    if (timedOut) Serial.print("TIMEOUT");
    else if (!rawValid) Serial.printf("none(%u)", raw);
    else Serial.printf("%u", raw);
    Serial.print(" mm  filt=");
    if (filtValid) Serial.printf("%u mm", filt); else Serial.print("none");
    Serial.printf("  state=%s  color=%s  gpio3_int/fb=%lu/%lu  sleep_in=%lus",
                  present ? "PRESENT" : "ABSENT",
                  displayTeam == 1 ? "BLUE" : "RED",
                  (unsigned long)intSamples, (unsigned long)fallbackSamples,
                  (unsigned long)idleRemS);
    if (gestureActive) Serial.printf("  held=%lu ms", (unsigned long)gestureHeld(now));
    Serial.printf("  tx ok/fail=%lu/%lu\n", (unsigned long)sendOk, (unsigned long)sendFail);
  }
#endif
}
