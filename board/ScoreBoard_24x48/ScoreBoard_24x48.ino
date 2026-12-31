// ===============================================
// Padel Scoreboard 24x48 v1.2 rules on the iPixel panel - ESP32-C6
//
// The rules, serve dots, colour cycle, deathmatch clock, and PADEL PIXEL
// boot match the wide 8x32 board.
//
// INPUT (since 2026-12-12): two green Holy-IOT BLE buttons over GATT (NimBLE-Arduino 2.5.0).
//   3 BLE client links at once: the iPixel panel + Button 1 (team 1) + Button 2 (team 2).
//   Each button: Nordic UART 6e400001.., notify 6e400003.., f315f30101 press, f315f30100 release.
//   Single = score that team (or skip the change-sides scroll), double (<350 ms) = undo,
//   hold >= 750 ms = deathmatch on/off.
//   No buttons in NVS: panel shows "BUTTON 1" (blue), press it, then "BUTTON 2" (red),
//   press the other one, then the logo plays. Serial 'x' (or BOOT 5 s+) clears and re-pairs.
//   ESP-NOW was removed. Build with --library .../NimBLE-Arduino-2.5.0.
//
// OLD INPUT notes (ESP-NOW code removed, iBeacon code left disabled):
//   USE_LEGACY_ESPNOW 1  old-school v1.1 remotes (remote/Scoreboard_V1_1-Remote).
//     Each remote has this board's Wi-Fi STA MAC hard-coded and sends
//     {cmd, team, data} over ESP-NOW (channel 0 = current, default 1, no encryption).
//     cmd 0 score | 1 undo | 99 reset | 100 battery | 101 sleep | 102 deathmatch.
//     team 1 = blue (left), team 2 = red. Remote battery / sleep go to Serial only.
//   USE_IBEACON_BUTTONS 1  the BLE iBeacon scheme described next. Currently OFF
//     (the BLE scan is not started at all, only the panel connection is used).
// Score buttons are generic iBeacon buttons (company 0x004C, type 02 15).
// The first press pairs and does not score. Team 1 is the first button,
// team 2 the second. Later presses score. Adverts from one press that
// arrive within 0.8 seconds count as that same press. Pairs stay in flash.
//
// Build: needs PartitionScheme=huge_app (image is ~1.5 MB, default app slot is 1.25 MB):
//   esp32:esp32:esp32c6:CDCOnBoot=cdc,PartitionScheme=huge_app
//
// Panel: 48 wide x 24 tall, public address c5:f5:fa:e7:ab:a9.
// The phone app has to be disconnected or the panel will not advertise.
//
// Board button is GPIO 9 (BOOT on the C6 devkit), switch to GND:
//   short (<1s) cycle colours | 1-5s deathmatch | 5s+ clear paired remotes
// There is no deep sleep. The hub has to stay connected to the panel.
//
// Serve: two orange marks in the outer column of the serving side.
//   Player 1 is the top pair. Player 2 is the bottom pair.
//   At 0-0 the first score press only starts that side's player 1.
//   Service then changes each game. In a tie-break the due server serves
//   one point, then each player serves two.
//
// Serial (USB CDC): 1 / 2 score, u undo, r reset, d deathmatch,
//   c colour, x clear pairs, p print pairs.
// ===============================================

#define USE_IBEACON_BUTTONS 0   // old BLE iBeacon scheme, must stay 0 (scan code is now Holy-IOT)
#define BTN_DOUBLE_MS 350       // Holy-IOT: second press within this of a release = double (undo)
#define BTN_HOLD_MS 750         // Holy-IOT: hold this long = deathmatch toggle
#define SIDES_SKIP_EVERY 4      // change-sides scroll: drop every 4th frame = 33% faster (0 = original speed)
#define BOOT_DEMO 0             // 1 = play the demo at boot. Serial 'g' still starts it.

#include <NimBLEDevice.h>
#include <Preferences.h>
#include "frames.h"
#include "fonts_aa.h"

static const char *PANEL_ADDRESS = "c5:f5:fa:e7:ab:a9";
static const char *WRITE_UUID = "0000fa02-0000-1000-8000-00805f9b34fb";
static const char *NOTIFY_UUID = "0000fa03-0000-1000-8000-00805f9b34fb";
static const char *SERVICE_UUID = "000000fa-0000-1000-8000-00805f9b34fb";

#define PANEL_W 48
#define PANEL_H 24
// BOOT button: GPIO 9 on the Beetle ESP32-C6, GPIO 0 on the Seeed XIAO ESP32S3.
#if CONFIG_IDF_TARGET_ESP32S3
#define BOOT_PIN 0
#else
#define BOOT_PIN 9
#endif
// Max BLE TX power differs per chip: +20 dBm on the C6, +9 dBm on the S3.
#if CONFIG_IDF_TARGET_ESP32C6
#define BLE_TX_DBM 20
#else
#define BLE_TX_DBM 9
#endif
#define HISTORY_LEN 16
#define PRESS_GAP_MS 500
#define BURST_GAP_MS 800
#define CLEAR_HOLD_MS 5000
#define DEATHMATCH_HOLD_MS 1000
#define DM_MAX_SECONDS 3600
#define STORE_MAGIC 0x24344804u  // 04 = Holy-IOT button MACs

#define COLOR_MODE_WHITE 1
#define COLOR_MODE_TEAMS 2
#define COLOR_MODE_YELLOW 3
#define COLOR_MODE_RED 4
#define COLOR_MODE_TEAMS_BLACK 0
#define COLOR_MODE_WHITE_BLACK 5
#define NUM_COLOR_MODES 6

struct Rgb {
  uint8_t r, g, b;
};

static const Rgb team1Color = {0, 30, 255};
static const Rgb team2Color = {255, 10, 20};
static const Rgb deathTeam1Color = {100, 0, 255};
static const Rgb deathTeam2Color = {255, 80, 0};
static const Rgb fadedTeam1 = {0, 4, 15};
static const Rgb fadedTeam2 = {15, 1, 3};
static const Rgb dimTeam1 = {0, 12, 45};
static const Rgb dimTeam2 = {30, 5, 8};
static const Rgb dimWhite = {30, 30, 30};
static const Rgb greenColor = {0, 255, 0};
static const Rgb yellowColor = {255, 255, 0};
static const Rgb orangeColor = {255, 165, 0};
static const Rgb whiteColor = {255, 255, 255};
static const Rgb blackColor = {0, 0, 0};

static const uint8_t smallFont[10][5] = {
  {0b111, 0b101, 0b101, 0b101, 0b111}, {0b010, 0b110, 0b010, 0b010, 0b111},
  {0b111, 0b001, 0b111, 0b100, 0b111}, {0b111, 0b001, 0b111, 0b001, 0b111},
  {0b101, 0b101, 0b111, 0b001, 0b001}, {0b111, 0b100, 0b111, 0b001, 0b111},
  {0b111, 0b100, 0b111, 0b101, 0b111}, {0b111, 0b001, 0b001, 0b001, 0b001},
  {0b111, 0b101, 0b111, 0b101, 0b111}, {0b111, 0b101, 0b111, 0b001, 0b111}
};
static const uint8_t smallA[5] = {0b111, 0b101, 0b111, 0b101, 0b101};
static const uint8_t smallD[5] = {0b110, 0b101, 0b101, 0b101, 0b110};
static const uint8_t smallS[5] = {0b111, 0b100, 0b111, 0b001, 0b111};
static const uint8_t smallP[5] = {0b111, 0b101, 0b111, 0b100, 0b100};
static const uint8_t smallDash[5] = {0b000, 0b000, 0b011, 0b000, 0b000};

static const uint8_t gameDigits[10][7] = {
  {0b01110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110},
  {0b00100, 0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110},
  {0b01110, 0b10001, 0b00001, 0b00010, 0b00100, 0b01000, 0b11111},
  {0b01110, 0b10001, 0b00001, 0b00110, 0b00001, 0b10001, 0b01110},
  {0b00010, 0b00110, 0b01010, 0b10010, 0b11111, 0b00010, 0b00010},
  {0b11111, 0b10000, 0b11110, 0b00001, 0b00001, 0b10001, 0b01110},
  {0b01110, 0b10000, 0b10000, 0b11110, 0b10001, 0b10001, 0b01110},
  {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b01000, 0b01000},
  {0b01110, 0b10001, 0b10001, 0b01110, 0b10001, 0b10001, 0b01110},
  {0b01110, 0b10001, 0b10001, 0b01111, 0b00001, 0b00001, 0b01110}
};

struct GameState {
  int points[2];
  int deuceCount;
  int advantageTeam;
  bool inTiebreak;
  int games[2][3];
  int currentSet;
  int sets[2];
  bool matchOver;
  int winner;
  bool deathMatchMode;
  int dmSeconds;
  int serveTeam;
  int servePlayer[2];
  bool serveChosen;
};

struct StoredRemote {
  uint8_t mac[6];
  uint8_t uuid[16];
  uint16_t major;
  uint16_t minor;
  uint8_t team;
  uint8_t used;
  char name[16];
};

struct Store {
  uint32_t magic;
  StoredRemote remotes[2];
};

struct Action {
  uint8_t mac[6];
  uint8_t uuid[16];
  uint16_t major;
  uint16_t minor;
  int8_t tx;
  int8_t rssi;
  char name[16];
};

struct Seen {
  uint8_t mac[6];
  uint16_t minor;
  uint32_t lastMs;
  uint32_t lastActMs;
  uint8_t used;
  uint8_t haveMinor;
};

enum View { VIEW_MAIN, VIEW_SETS, VIEW_OVER };

static int points[2] = {0, 0};
static int deuceCount = 0;
static int advantageTeam = -1;
static bool inTiebreak = false;
static int games[2][3] = {{0}};
static int currentSet = 0;
static int sets[2] = {0, 0};
static bool matchOver = false;
static int winner = -1;
static bool deathMatchMode = false;
static uint8_t colorMode = COLOR_MODE_TEAMS_BLACK;
static int serveTeam = 0;
static int servePlayer[2] = {0, 0};
static bool serveChosen = false;
static unsigned long dmStartTime = 0;
static int dmSeconds = 0;
static GameState history[HISTORY_LEN];
static int historyCount = 0;

static bool demoOn = BOOT_DEMO;
static View view = VIEW_MAIN;
static bool screenDirty = true;
static bool animateOver = false;
static unsigned long phaseUntil = 0;
static bool needSideSwap = false;
static bool swapping = false;

static uint8_t fb[PANEL_H * PANEL_W * 3];
static Store store;
static Preferences prefs;

static NimBLEClient *client = nullptr;
static NimBLERemoteCharacteristic *writeChar = nullptr;
static uint16_t attPayload = 20;
static volatile bool gotAck = false;
static volatile uint8_t ackStatus = 0xff;

static Action actionQ[8];
static volatile uint8_t qHead = 0;
static volatile uint8_t qTail = 0;
static Seen seen[32];

// Holy-IOT button events, queued from the NimBLE host task.
struct BtnEv {
  uint8_t mac[6];
  uint8_t press;
  uint32_t t;
};
static BtnEv bq[32];
static volatile uint8_t bqHead = 0;
static volatile uint8_t bqTail = 0;
struct Gesture {
  bool down, holdFired, consumed, pendingSingle;
  uint32_t pressAt, releaseAt;
};
static Gesture gest[2];
static volatile uint8_t regPhase = 0;  // 0 done | 1 waiting for Button 1 | 2 waiting for Button 2
static uint32_t swapEndMs = 0;         // presses before this were used to cut the change-sides scroll
static volatile int8_t btnBatt[2] = {-1, -1};  // battery % from byte 1 of each button's 0x5242 advert
static volatile bool battDirty = false;
// Battery seen in 0x5242 adverts, cached by MAC (also before/during pairing).
struct BattSeen { uint8_t mac[6]; int8_t batt; bool used; };
static BattSeen battCache[8];
static void cacheBatt(const uint8_t mac[6], int batt) {
  if (batt < 0 || batt > 100) return;
  int slot = -1;
  for (int i = 0; i < 8; i++) {
    if (battCache[i].used && memcmp(battCache[i].mac, mac, 6) == 0) { slot = i; break; }
    if (!battCache[i].used && slot < 0) slot = i;
  }
  if (slot < 0) slot = 0;
  memcpy(battCache[slot].mac, mac, 6);
  battCache[slot].batt = (int8_t)batt;
  battCache[slot].used = true;
}
static int cachedBatt(const uint8_t mac[6]) {
  for (int i = 0; i < 8; i++) {
    if (battCache[i].used && memcmp(battCache[i].mac, mac, 6) == 0) return battCache[i].batt;
  }
  return -1;
}
// Signal strength (RSSI, dBm), cached by MAC from adverts and refreshed from
// the connection after every press. 0 = unknown.
struct RssiSeen { uint8_t mac[6]; int8_t rssi; bool used; };
static RssiSeen rssiCache[8];
static int8_t btnRssi[2] = {0, 0};
static void cacheRssi(const uint8_t mac[6], int rssi) {
  if (rssi >= 0 || rssi < -127) return;
  int slot = -1;
  for (int i = 0; i < 8; i++) {
    if (rssiCache[i].used && memcmp(rssiCache[i].mac, mac, 6) == 0) { slot = i; break; }
    if (!rssiCache[i].used && slot < 0) slot = i;
  }
  if (slot < 0) slot = 0;
  memcpy(rssiCache[slot].mac, mac, 6);
  rssiCache[slot].rssi = (int8_t)rssi;
  rssiCache[slot].used = true;
}
static int cachedRssi(const uint8_t mac[6]) {
  for (int i = 0; i < 8; i++) {
    if (rssiCache[i].used && memcmp(rssiCache[i].mac, mac, 6) == 0) return rssiCache[i].rssi;
  }
  return 0;
}
static void refreshTeamRssi() {
  for (int t = 0; t < 2; t++) {
    if (!store.remotes[t].used) continue;
    int c = cachedRssi(store.remotes[t].mac);
    if (c < 0) btnRssi[t] = (int8_t)c;
  }
}
// -95 dBm = 1 LED ... -45 dBm = 10 LEDs (5 dB per LED), clamped 1..10. 0 if unknown.
static int rssiLevel(int r) {
  if (r >= 0) return 0;
  int l = (r + 95) / 5 + 1;
  if (r + 95 < 0 && (r + 95) % 5) l--;
  if (l < 1) l = 1;
  if (l > 10) l = 10;
  return l;
}

static void refreshTeamBatt() {
  for (int t = 0; t < 2; t++) {
    if (!store.remotes[t].used) continue;
    int c = cachedBatt(store.remotes[t].mac);
    if (c >= 0 && btnBatt[t] != c) {
      btnBatt[t] = (int8_t)c;
      battDirty = true;
    }
  }
}

static bool linked() {
  return client != nullptr && client->isConnected() && writeChar != nullptr;
}

static uint32_t crc32(const uint8_t *data, size_t len) {
  uint32_t c = 0xffffffffu;
  for (size_t i = 0; i < len; i++) {
    c ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
    }
  }
  return c ^ 0xffffffffu;
}

static uint32_t adler32(const uint8_t *data, size_t len) {
  uint32_t s1 = 1;
  uint32_t s2 = 0;
  for (size_t i = 0; i < len; i++) {
    s1 += data[i];
    if (s1 >= 65521) s1 -= 65521;
    s2 += s1;
    if (s2 >= 65521) s2 -= 65521;
  }
  return (s2 << 16) | s1;
}

static void setPx(int x, int y, Rgb color) {
  if ((unsigned)x >= PANEL_W || (unsigned)y >= PANEL_H) return;
  uint8_t *p = fb + (y * PANEL_W + x) * 3;
  p[0] = color.r;
  p[1] = color.g;
  p[2] = color.b;
}

static void fillRect(int x, int y, int w, int h, Rgb color) {
  for (int yy = 0; yy < h; yy++) {
    for (int xx = 0; xx < w; xx++) setPx(x + xx, y + yy, color);
  }
}

static void drawGlyph(int x, int y, const uint8_t *rows, int nRows, int nCols, int scale, Rgb color) {
  for (int row = 0; row < nRows; row++) {
    uint8_t bits = rows[row];
    for (int col = 0; col < nCols; col++) {
      if (bits & (1 << (nCols - 1 - col))) {
        fillRect(x + col * scale, y + row * scale, scale, scale, color);
      }
    }
  }
}

static const uint8_t *smallGlyph(char ch) {
  if (ch >= '0' && ch <= '9') return smallFont[ch - '0'];
  if (ch == 'A') return smallA;
  if (ch == 'D') return smallD;
  if (ch == 'S') return smallS;
  if (ch == 'P') return smallP;
  if (ch == '-') return smallDash;
  return nullptr;
}

static void drawSmallChar(int x, int y, char ch, Rgb color, int scale) {
  const uint8_t *font = smallGlyph(ch);
  if (font) drawGlyph(x, y, font, 5, 3, scale, color);
}

static void drawSmallText(int x, int y, const char *text, Rgb color, int scale) {
  int step = 4 * scale;
  for (int i = 0; text[i] != '\0'; i++) drawSmallChar(x + i * step, y, text[i], color, scale);
}

static void drawGameDigit(int x, int y, int digit, Rgb color, int scale) {
  if (digit < 0) digit = 0;
  if (digit > 9) digit = 9;
  drawGlyph(x, y, gameDigits[digit], 7, 5, scale, color);
}

static Rgb brighten40(Rgb color) {
  return Rgb{
    (uint8_t)min(255, color.r * 14 / 10),
    (uint8_t)min(255, color.g * 14 / 10),
    (uint8_t)min(255, color.b * 14 / 10)
  };
}

static bool isBlackBackground() {
  return colorMode == COLOR_MODE_TEAMS_BLACK || colorMode == COLOR_MODE_WHITE_BLACK;
}

static Rgb fadedFor(int team) {
  if (isBlackBackground()) return blackColor;
  Rgb base = (team == 0) ? fadedTeam1 : fadedTeam2;
  if (colorMode == COLOR_MODE_TEAMS) return base;
  return brighten40(base);
}

static void drawBackground() {
  Rgb left = fadedFor(0);
  Rgb right = fadedFor(1);
  for (int y = 0; y < PANEL_H; y++) {
    for (int x = 0; x < PANEL_W; x++) setPx(x, y, x < PANEL_W / 2 ? left : right);
  }
}

static Rgb scoreColor(int team) {
  switch (colorMode) {
    case COLOR_MODE_TEAMS:
    case COLOR_MODE_TEAMS_BLACK: return (team == 0) ? team1Color : team2Color;
    case COLOR_MODE_YELLOW: return yellowColor;
    case COLOR_MODE_RED: return Rgb{255, 0, 0};
    default: return whiteColor;
  }
}

static Rgb dimScore(Rgb color) {
  return Rgb{(uint8_t)(color.r / 6), (uint8_t)(color.g / 6), (uint8_t)(color.b / 6)};
}

static Rgb setScoreColor(int team, int set) {
  bool played = set <= currentSet;
  Rgb color = scoreColor(team);
  if (played) return color;
  if (colorMode == COLOR_MODE_WHITE || colorMode == COLOR_MODE_WHITE_BLACK) return dimWhite;
  if (colorMode == COLOR_MODE_TEAMS || colorMode == COLOR_MODE_TEAMS_BLACK) {
    return (team == 0) ? dimTeam1 : dimTeam2;
  }
  return dimScore(color);
}

static const char *pointStr(int team) {
  if (inTiebreak) {
    static char buf[2][4];
    int side = team & 1;
    snprintf(buf[side], sizeof(buf[0]), "%02d", points[team]);
    return buf[side];
  }
  if (points[team] < 3) {
    const char *strs[] = {"00", "15", "30"};
    return strs[points[team]];
  }
  if (advantageTeam == -1 && deuceCount >= 2) return "SP";
  if (advantageTeam == team) return "AD";
  return "40";
}

static void advanceServe() {
  servePlayer[serveTeam] ^= 1;
  serveTeam ^= 1;
}

static void currentServer(int *teamOut, int *playerOut) {
  int p0 = servePlayer[0];
  int p1 = servePlayer[1];
  int t = serveTeam;
  if (!inTiebreak) {
    *teamOut = t;
    *playerOut = (t == 0) ? p0 : p1;
    return;
  }
  int played = points[0] + points[1];
  if (played <= 0) {
    *teamOut = t;
    *playerOut = (t == 0) ? p0 : p1;
    return;
  }
  played -= 1;
  if (t == 0) p0 ^= 1;
  else p1 ^= 1;
  t ^= 1;
  while (played >= 2) {
    played -= 2;
    if (t == 0) p0 ^= 1;
    else p1 ^= 1;
    t ^= 1;
  }
  *teamOut = t;
  *playerOut = (t == 0) ? p0 : p1;
}

// Each wide-board dot is drawn as a 2x2 block so it stays readable on 24 rows.
static void drawDot(int x, int y) {
  fillRect(x, y, 2, 2, orangeColor);
}

static void drawServeDots() {
  if (!serveChosen || deathMatchMode || matchOver) return;
  int team, player;
  currentServer(&team, &player);
  int x = (team == 0) ? 0 : PANEL_W - 2;
  int y = (player == 0) ? 0 : PANEL_H - 4;
  drawDot(x, y);
  drawDot(x, y + 2);
}

static void drawPairMarks() {
  if (!store.remotes[0].used) fillRect(21, 0, 2, 2, orangeColor);
  if (!store.remotes[1].used) fillRect(25, 0, 2, 2, orangeColor);
}

static void drawBigPoints(int team, Rgb color);
static void drawSetRow(int team);

// Rally score (00/15/30/40/AD/SP) on top, three set scores along the bottom.
// The outer 2 px stay clear so the serve dots are not covered.
static void drawSideScore(int team, Rgb color) {
  drawBigPoints(team, color);
  drawSetRow(team);
}

static void drawDeathmatch();

static void drawBorder(Rgb color) {
  for (int x = 0; x < PANEL_W; x++) {
    setPx(x, 0, color);
    setPx(x, PANEL_H - 1, color);
  }
  for (int y = 0; y < PANEL_H; y++) {
    setPx(0, y, color);
    setPx(PANEL_W - 1, y, color);
  }
}

static void drawMarch(int offset, Rgb win) {
  for (int x = 0; x < PANEL_W; x++) {
    Rgb color = ((x + offset) & 1) ? win : whiteColor;
    setPx(x, 0, color);
    setPx(x, PANEL_H - 1, color);
  }
  for (int y = 1; y < PANEL_H - 1; y++) {
    Rgb color = ((y + offset) & 1) ? win : whiteColor;
    setPx(0, y, color);
    setPx(PANEL_W - 1, y, color);
  }
}

static bool btnLinked(int team);

// Button battery: 10 contiguous pixels in the outer column, x 0 = Button 1
// (team 1), x 47 = Button 2 (team 2), rows 7..16, filling from row 16 upward,
// 10% each (1-10% = 1 ... 91-100% = 10).
//   connected, battery known : lit = green, unlit = dim green
//   connected, battery unknown: all 10 dim green
//   registered but disconnected / out of reach: all 10 red
//   not registered: nothing
// Serve dots use rows 0-3 (top) and 20-23 (bottom) of the outer columns, and the
// score/set/deathmatch digits stay inside x 2..45, so rows 7..16 on x 0/47 are free.
static void drawBattery() {
  for (int t = 0; t < 2; t++) {
    if (!store.remotes[t].used) continue;
    int x = (t == 0) ? 0 : PANEL_W - 1;
    if (!btnLinked(t)) {
      for (int i = 0; i < 10; i++) setPx(x, 16 - i, Rgb{255, 0, 0});
      continue;
    }
    int b = btnBatt[t];
    int lit = (b < 0) ? 0 : (b <= 0 ? 0 : (b + 9) / 10);
    if (lit > 10) lit = 10;
    for (int i = 0; i < 10; i++) setPx(x, 16 - i, (i < lit) ? Rgb{0, 255, 0} : Rgb{0, 45, 0});
  }
}

// Signal bar: 10 contiguous pixels next to the battery bar, x 1 = Button 1,
// x 46 = Button 2, rows 7..16, filling from row 16 upward.
//   connected: lit = bright cyan, unlit = dim cyan (all dim if unknown)
//   registered but out of reach: all 10 red
//   not registered: nothing
static void drawSignal() {
  for (int t = 0; t < 2; t++) {
    if (!store.remotes[t].used) continue;
    int x = (t == 0) ? 1 : PANEL_W - 2;
    if (!btnLinked(t)) {
      for (int i = 0; i < 10; i++) setPx(x, 16 - i, Rgb{255, 0, 0});
      continue;
    }
    int lit = rssiLevel(btnRssi[t]);
    for (int i = 0; i < 10; i++) setPx(x, 16 - i, (i < lit) ? Rgb{0, 255, 255} : Rgb{0, 40, 45});
  }
}

static void renderMain() {
  drawBackground();
  if (deathMatchMode) {
    drawDeathmatch();
  } else {
    drawSideScore(0, scoreColor(0));
    drawSideScore(1, scoreColor(1));
    drawServeDots();
  }
  drawPairMarks();
  drawBattery();
  drawSignal();
}

static void renderSets() {
  drawBackground();
  drawSideScore(0, scoreColor(0));
  drawSideScore(1, scoreColor(1));
  drawServeDots();
  drawPairMarks();
  drawBattery();
  drawSignal();
}

static void onNotify(NimBLERemoteCharacteristic *, uint8_t *data, size_t length, bool) {
  if (length >= 5 && data[2] == 0x02 && data[3] == 0x00) {
    ackStatus = data[4];
    gotAck = true;
  }
}

static void pauseScan() {
  NimBLEScan *scan = NimBLEDevice::getScan();
  if (scan->isScanning()) scan->stop();
}

static void startScan();

static bool writeAll(const uint8_t *data, size_t total, bool oneShot) {
  if (!linked()) return false;
  if (oneShot) return writeChar->writeValue(const_cast<uint8_t *>(data), total, true);

  size_t slice = attPayload;
  if (slice > 200) slice = 200;
  if (slice < 20) slice = 20;
  for (size_t off = 0; off < total;) {
    size_t n = total - off;
    if (n > slice) n = slice;
    bool wrote = false;
    for (int attempt = 0; attempt < 6 && !wrote; attempt++) {
      wrote = writeChar->writeValue(const_cast<uint8_t *>(data + off), n, false);
      if (!wrote) delay(10);
    }
    if (!wrote) return false;
    off += n;
    if (off < total) delay(6);
  }
  return true;
}

static bool sendPngBytes(const uint8_t *png, size_t pngLen) {
  static uint8_t packet[16 + 4096];
  if (!linked() || pngLen == 0 || pngLen > 4096) return false;
  uint32_t total = 16 + (uint32_t)pngLen;
  uint32_t sum = crc32(png, pngLen);
  packet[0] = total & 0xff;
  packet[1] = (total >> 8) & 0xff;
  packet[2] = 0x02;
  packet[3] = 0x00;
  packet[4] = 0x00;
  packet[5] = pngLen & 0xff;
  packet[6] = (pngLen >> 8) & 0xff;
  packet[7] = (pngLen >> 16) & 0xff;
  packet[8] = (pngLen >> 24) & 0xff;
  packet[9] = sum & 0xff;
  packet[10] = (sum >> 8) & 0xff;
  packet[11] = (sum >> 16) & 0xff;
  packet[12] = (sum >> 24) & 0xff;
  packet[13] = 0x00;
  packet[14] = 0x00;
  packet[15] = 0x0d;
  memcpy(packet + 16, png, pngLen);

  // Leave the scan running. These buttons send one advert per click, and
  // stopping the scan for the picture drops that click.
  uint32_t started = millis();
  bool ok = false;
  for (int pass = 0; pass < 2 && !ok; pass++) {
    gotAck = false;
    ackStatus = 0xff;
    bool wrote = writeAll(packet, total, pass == 1);
    uint32_t until = millis() + (pngLen > 600 ? 2000 : 800);
    while ((int32_t)(until - millis()) > 0) {
      if (gotAck && ackStatus == 0) break;
      if (gotAck && ackStatus == 3) break;
      if (gotAck && ackStatus == 1) gotAck = false;
      delay(5);
    }
    ok = wrote && gotAck && ackStatus == 3;
    if (!ok && pass == 0) Serial.println("sliced upload missed, retrying as one write");
  }
  Serial.printf("png %u bytes ack=%d status=%u in %ums\n",
                (unsigned)pngLen, gotAck, ackStatus, (unsigned)(millis() - started));
  return ok;
}

static uint8_t *writeChunk(uint8_t *p, const char *type, const uint8_t *data, uint32_t len) {
  p[0] = (len >> 24) & 0xff;
  p[1] = (len >> 16) & 0xff;
  p[2] = (len >> 8) & 0xff;
  p[3] = len & 0xff;
  memcpy(p + 4, type, 4);
  if (len && data) memcpy(p + 8, data, len);
  uint32_t sum = crc32(p + 4, 4 + len);
  uint8_t *end = p + 8 + len;
  end[0] = (sum >> 24) & 0xff;
  end[1] = (sum >> 16) & 0xff;
  end[2] = (sum >> 8) & 0xff;
  end[3] = sum & 0xff;
  return end + 4;
}

static size_t buildPng(uint8_t *dst) {
  static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
  static const uint8_t ihdr[13] = {0, 0, 0, 48, 0, 0, 0, 24, 8, 2, 0, 0, 0};
  memcpy(dst, sig, 8);
  uint8_t *p = writeChunk(dst + 8, "IHDR", ihdr, 13);

  static uint8_t raw[PANEL_H * (1 + PANEL_W * 3)];
  size_t n = 0;
  for (int y = 0; y < PANEL_H; y++) {
    raw[n++] = 0;
    memcpy(raw + n, fb + y * PANEL_W * 3, PANEL_W * 3);
    n += PANEL_W * 3;
  }

  static uint8_t zlib[16 + sizeof(raw)];
  zlib[0] = 0x78;
  zlib[1] = 0x01;
  zlib[2] = 0x01;
  zlib[3] = n & 0xff;
  zlib[4] = (n >> 8) & 0xff;
  uint16_t nlen = (uint16_t)~(uint16_t)n;
  zlib[5] = nlen & 0xff;
  zlib[6] = (nlen >> 8) & 0xff;
  memcpy(zlib + 7, raw, n);
  uint32_t ad = adler32(raw, n);
  zlib[7 + n] = (ad >> 24) & 0xff;
  zlib[8 + n] = (ad >> 16) & 0xff;
  zlib[9 + n] = (ad >> 8) & 0xff;
  zlib[10 + n] = ad & 0xff;
  p = writeChunk(p, "IDAT", zlib, (uint32_t)(11 + n));
  p = writeChunk(p, "IEND", nullptr, 0);
  return (size_t)(p - dst);
}

static bool showFrame() {
  static uint8_t png[4096];
  size_t n = buildPng(png);
  if (n > sizeof(png)) return false;
  return sendPngBytes(png, n);
}

// True when a remote press is queued, the board button is down, or a serial
// key is waiting. Used to cut the change-sides animation short.
static bool pressPending();

// Returns false if it stopped early because of a press. It only stops between
// whole frames, so the panel is never left half-drawn.
// skipEvery > 0 drops every skipEvery-th frame (never the last one). Each frame
// is a full picture and costs one panel round trip, so this speeds the scroll up.
static bool playFrames(int begin, int count, bool abortable = false, int skipEvery = 0) {
  for (int i = 0; i < count; i++) {
    if (!linked()) return true;
    if (skipEvery > 0 && i != count - 1 && (i % skipEvery) == skipEvery - 1) continue;
    if (abortable && pressPending()) return false;
    const AnimFrame &frame = kFrames[begin + i];
    sendPngBytes(frame.png, frame.len);
    if (frame.holdMs) {
      if (!abortable) {
        delay(frame.holdMs);
      } else {
        uint32_t until = millis() + frame.holdMs;
        while ((int32_t)(millis() - until) < 0) {
          if (pressPending()) return false;
          delay(5);
        }
      }
    }
  }
  return true;
}

static void captureState(GameState *s) {
  memcpy(s->points, points, sizeof(points));
  s->deuceCount = deuceCount;
  s->advantageTeam = advantageTeam;
  s->inTiebreak = inTiebreak;
  memcpy(s->games, games, sizeof(games));
  s->currentSet = currentSet;
  memcpy(s->sets, sets, sizeof(sets));
  s->matchOver = matchOver;
  s->winner = winner;
  s->deathMatchMode = deathMatchMode;
  s->dmSeconds = dmSeconds;
  s->serveTeam = serveTeam;
  s->servePlayer[0] = servePlayer[0];
  s->servePlayer[1] = servePlayer[1];
  s->serveChosen = serveChosen;
}

static void restoreState(const GameState *s) {
  memcpy(points, s->points, sizeof(points));
  deuceCount = s->deuceCount;
  advantageTeam = s->advantageTeam;
  inTiebreak = s->inTiebreak;
  memcpy(games, s->games, sizeof(games));
  currentSet = s->currentSet;
  memcpy(sets, s->sets, sizeof(sets));
  matchOver = s->matchOver;
  winner = s->winner;
  deathMatchMode = s->deathMatchMode;
  dmSeconds = s->dmSeconds;
  serveTeam = s->serveTeam;
  servePlayer[0] = s->servePlayer[0];
  servePlayer[1] = s->servePlayer[1];
  serveChosen = s->serveChosen;
}

static void pushHistory() {
  if (historyCount == HISTORY_LEN) {
    memmove(&history[0], &history[1], sizeof(GameState) * (HISTORY_LEN - 1));
    historyCount = HISTORY_LEN - 1;
  }
  captureState(&history[historyCount++]);
}

static void resetAll() {
  memset(points, 0, sizeof(points));
  deuceCount = 0;
  advantageTeam = -1;
  inTiebreak = false;
  memset(games, 0, sizeof(games));
  currentSet = 0;
  memset(sets, 0, sizeof(sets));
  matchOver = false;
  winner = -1;
  dmSeconds = 0;
  historyCount = 0;
  serveTeam = 0;
  servePlayer[0] = 0;
  servePlayer[1] = 0;
  serveChosen = false;
  view = VIEW_MAIN;
  animateOver = false;
  needSideSwap = false;
}

static bool matchIsBlank() {
  if (deathMatchMode || inTiebreak || matchOver || currentSet) return false;
  if (points[0] || points[1] || deuceCount || advantageTeam != -1) return false;
  if (sets[0] || sets[1]) return false;
  for (int set = 0; set < 3; set++) {
    if (games[0][set] || games[1][set]) return false;
  }
  return true;
}

static void handleGameWon(int team) {
  if (deathMatchMode) return;
  points[0] = points[1] = 0;
  deuceCount = 0;
  advantageTeam = -1;
  games[team][currentSet]++;
  int total = games[0][currentSet] + games[1][currentSet];
  bool needSwap = (total % 2 == 1);
  if (inTiebreak) {
    if (games[team][currentSet] >= 7 && games[team][currentSet] - games[1 - team][currentSet] >= 2) {
      inTiebreak = false;
      sets[team]++;
      if (sets[team] >= 2) {
        matchOver = true;
        winner = team;
      } else {
        currentSet++;
      }
    }
  } else if (games[team][currentSet] >= 6 && games[team][currentSet] - games[1 - team][currentSet] >= 2) {
    sets[team]++;
    if (sets[team] >= 2) {
      matchOver = true;
      winner = team;
    } else {
      currentSet++;
    }
  } else if (games[0][currentSet] == 6 && games[1][currentSet] == 6) {
    inTiebreak = true;
  }
  advanceServe();
  if (matchOver) {
    view = VIEW_OVER;
    animateOver = true;
    needSideSwap = false;
  } else {
    view = VIEW_SETS;
    phaseUntil = millis() + 5000;
    needSideSwap = needSwap;
  }
  screenDirty = true;
}

// animate=false skips the change-sides animation (a press arrived while the
// set scores were up). The press itself is applied by the caller.
static void finishSideSwap(bool animate = true) {
  if (!needSideSwap) return;
  needSideSwap = false;
  if (!animate) {
    Serial.println("change sides skipped by press");
    view = VIEW_MAIN;
    screenDirty = true;
    return;
  }
  swapping = true;
  // Change-sides scroll: all 85 frames have 0 ms hold, the pace is the panel round
  // trip (~100-160 ms per frame). Dropping every 4th frame (64 of 85) makes it 33% faster.
  bool done = playFrames(kSidesIndex, kSidesCount, true, SIDES_SKIP_EVERY);
  swapEndMs = millis();
  swapping = false;
  view = VIEW_MAIN;
  if (!done) {
    // Redraw the real score screen over whatever frame was last shown.
    Serial.println("change sides aborted by press");
    screenDirty = true;
  }
}

static void scorePoint(int team) {
  if (matchOver || team < 0 || team > 1) return;
  finishSideSwap(false);
  if (!serveChosen && matchIsBlank()) {
    pushHistory();
    serveTeam = team;
    servePlayer[0] = 0;
    servePlayer[1] = 0;
    serveChosen = true;
    view = VIEW_MAIN;
    Serial.printf("Serve started: team %d player 1\n", team + 1);
    screenDirty = true;
    return;
  }
  pushHistory();
  bool wonGame = false;
  if (deathMatchMode) {
    points[team] = constrain(points[team] + 1, 0, 99);
  } else {
    int other = 1 - team;
    if (inTiebreak) {
      points[team]++;
      if (points[team] >= 7 && points[team] - points[other] >= 2) wonGame = true;
    } else if (points[team] < 3) {
      points[team]++;
    } else if (points[other] < 3) {
      wonGame = true;
    } else if (advantageTeam == -1) {
      if (deuceCount >= 2) wonGame = true;
      else advantageTeam = team;
    } else if (advantageTeam == team) {
      wonGame = true;
    } else {
      advantageTeam = -1;
      deuceCount++;
    }
  }
  if (wonGame) handleGameWon(team);
  else {
    view = VIEW_MAIN;
    screenDirty = true;
  }
  Serial.printf("score team %d now %s-%s games %d-%d\n",
                team + 1, pointStr(0), pointStr(1), games[0][currentSet], games[1][currentSet]);
}

static void undoPoint() {
  if (historyCount <= 0) return;
  restoreState(&history[--historyCount]);
  if (deathMatchMode) dmStartTime = millis() - (unsigned long)dmSeconds * 1000UL;
  view = matchOver ? VIEW_OVER : VIEW_MAIN;
  animateOver = false;
  needSideSwap = false;
  swapping = false;
  screenDirty = true;
  Serial.println("undo");
}

static void toggleDeathmatch() {
  deathMatchMode = !deathMatchMode;
  if (deathMatchMode) {
    dmStartTime = millis();
    dmSeconds = 0;
    resetAll();
    deathMatchMode = true;
  }
  view = VIEW_MAIN;
  screenDirty = true;
  Serial.printf("deathmatch %s\n", deathMatchMode ? "on" : "off");
}

static void macText(const uint8_t mac[6], char *out, size_t n) {
  snprintf(out, n, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void uuidText(const uint8_t uuid[16], char *out, size_t n) {
  snprintf(out, n,
           "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7],
           uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
}

static bool sameMac(const uint8_t *a, const uint8_t *b) {
  return memcmp(a, b, 6) == 0;
}

static void loadRemotes() {
  memset(&store, 0, sizeof(store));
  store.magic = STORE_MAGIC;
  prefs.begin("padel24", true);
  size_t n = prefs.getBytes("remotes", &store, sizeof(store));
  prefs.end();
  if (n != sizeof(store) || store.magic != STORE_MAGIC) {
    memset(&store, 0, sizeof(store));
    store.magic = STORE_MAGIC;
  }
}

static void saveRemotes() {
  store.magic = STORE_MAGIC;
  prefs.begin("padel24", false);
  prefs.putBytes("remotes", &store, sizeof(store));
  prefs.end();
}

static void printRemotes() {
  int count = 0;
  for (int i = 0; i < 2; i++) {
    if (!store.remotes[i].used) continue;
    count++;
    char mac[18];
    macText(store.remotes[i].mac, mac, sizeof(mac));
    Serial.printf("Button %d (team %d) mac=%s\n", i + 1, i + 1, mac);
  }
  if (count < 2) Serial.println("Holy-IOT buttons not registered: panel will ask for Button 1 then Button 2.");
}

static void clearRemotes() {
  memset(&store, 0, sizeof(store));
  store.magic = STORE_MAGIC;
  saveRemotes();
  Serial.println("button MACs cleared from NVS, restarting into registration");
  Serial.flush();
  delay(300);
  ESP.restart();
}

static bool uuidBlank(const uint8_t *uuid) {
  for (int i = 0; i < 16; i++) {
    if (uuid[i]) return false;
  }
  return true;
}

static int matchRemote(const Action *a) {
  int loose = -1;
  int looseCount = 0;
  for (int i = 0; i < 2; i++) {
    StoredRemote *r = &store.remotes[i];
    if (!r->used) continue;
    if (sameMac(r->mac, a->mac)) return i;
    if (uuidBlank(r->uuid) || uuidBlank(a->uuid)) continue;
    if (memcmp(r->uuid, a->uuid, 16) == 0 && r->major == a->major && r->minor == a->minor) return i;
    if (memcmp(r->uuid, a->uuid, 16) == 0 && r->major == a->major) {
      loose = i;
      looseCount++;
    }
  }
  if (looseCount == 1) return loose;
  return -1;
}

static void rememberRemote(int slot, const Action *a) {
  StoredRemote *r = &store.remotes[slot];
  memcpy(r->mac, a->mac, 6);
  memcpy(r->uuid, a->uuid, 16);
  r->major = a->major;
  r->minor = a->minor;
  r->team = slot;
  r->used = 1;
  memset(r->name, 0, sizeof(r->name));
  strncpy(r->name, a->name, sizeof(r->name) - 1);
  saveRemotes();
  char mac[18];
  char uuid[48];
  macText(a->mac, mac, sizeof(mac));
  uuidText(a->uuid, uuid, sizeof(uuid));
  Serial.printf("PAIRED team %d mac=%s name=%s major=%u minor=%u uuid=%s\n",
                slot + 1, mac, r->name[0] ? r->name : "-", a->major, a->minor, uuid);
  screenDirty = true;
}

// One physical press is a short burst. Extra packets of the same button
// inside BURST_GAP_MS must not pair twice or add another point.
static bool sameBurst(const Action *a, uint32_t now) {
  struct Burst {
    uint8_t mac[6];
    uint8_t uuid[16];
    uint16_t major;
    uint32_t ms;
    uint8_t used;
  };
  static Burst burst[4];
  for (int i = 0; i < 4; i++) {
    if (!burst[i].used) continue;
    bool same = sameMac(burst[i].mac, a->mac);
    if (!same && !uuidBlank(a->uuid) && !uuidBlank(burst[i].uuid)) {
      same = memcmp(burst[i].uuid, a->uuid, 16) == 0 && burst[i].major == a->major;
    }
    if (!same) continue;
    if (now - burst[i].ms < BURST_GAP_MS) return true;
    burst[i].ms = now;
    memcpy(burst[i].mac, a->mac, 6);
    return false;
  }
  int slot = 0;
  for (int i = 0; i < 4; i++) {
    if (!burst[i].used || burst[i].ms < burst[slot].ms) slot = i;
  }
  memset(&burst[slot], 0, sizeof(burst[slot]));
  memcpy(burst[slot].mac, a->mac, 6);
  memcpy(burst[slot].uuid, a->uuid, 16);
  burst[slot].major = a->major;
  burst[slot].ms = now;
  burst[slot].used = 1;
  return false;
}

static void handleBeacon(const Action *a) {
  if (sameBurst(a, millis())) return;
  int slot = matchRemote(a);
  if (slot < 0) {
    if (!store.remotes[0].used) slot = 0;
    else if (!store.remotes[1].used) slot = 1;
    else {
      char mac[18];
      macText(a->mac, mac, sizeof(mac));
      Serial.printf("button ignored (two already paired) mac=%s name=%s\n",
                    mac, a->name[0] ? a->name : "-");
      return;
    }
    rememberRemote(slot, a);
    return;
  }
  if (store.remotes[slot].minor != a->minor || !sameMac(store.remotes[slot].mac, a->mac)) {
    store.remotes[slot].minor = a->minor;
    memcpy(store.remotes[slot].mac, a->mac, 6);
    saveRemotes();
  }
  Serial.printf("PRESS team %d\n", slot + 1);
  scorePoint(slot);
}

// Ends the boot demo for good and leaves a clean 0-0 match. Deathmatch goes
// back to off, which is how the board was before the demo started.
static void endDemo() {
  demoOn = false;
  deathMatchMode = false;
  resetAll();
  dmSeconds = 0;
  screenDirty = true;
  Serial.println("demo ended, match reset to 0-0");
}


static bool pressPending() {
  for (uint8_t i = bqTail; i != bqHead; i = (uint8_t)((i + 1) % 32)) {
    if (bq[i].press) return true;
  }
  for (int t = 0; t < 2; t++) {
    if (gest[t].pendingSingle) return true;
  }
  if (digitalRead(BOOT_PIN) == LOW) return true;
  if (Serial.available()) return true;
  return false;
}

static bool pushAction(const Action &a) {
  uint8_t next = (uint8_t)((qHead + 1) % 8);
  if (next == qTail) return false;
  actionQ[qHead] = a;
  __sync_synchronize();
  qHead = next;
  return true;
}

static bool popAction(Action *out) {
  if (qTail == qHead) return false;
  *out = actionQ[qTail];
  __sync_synchronize();
  qTail = (uint8_t)((qTail + 1) % 8);
  return true;
}

static bool parseMac(const char *s, uint8_t out[6]) {
  int n = 0;
  for (int i = 0; i < 6; i++) {
    unsigned v = 0;
    if (i && s[n++] != ':') return false;
    for (int k = 0; k < 2; k++) {
      char c = s[n++];
      v <<= 4;
      if (c >= '0' && c <= '9') v += c - '0';
      else if (c >= 'a' && c <= 'f') v += c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v += c - 'A' + 10;
      else return false;
    }
    out[i] = (uint8_t)v;
  }
  return true;
}

// ---------------- Holy-IOT BLE GATT buttons ----------------
static const char *NUS_SVC = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
static const char *NUS_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";

struct BtnConn {
  NimBLEClient *client;
  uint8_t mac[6];
  volatile bool connected;
  bool used;
  volatile bool dropped;  // set by onDisconnect (NimBLE task), handled in loop
};
static BtnConn conns[2];
static volatile bool wantBtn = false;
static NimBLEAddress pendBtn;
static portMUX_TYPE btnMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t btnRetryMs = 0;

static int teamOf(const uint8_t mac[6]) {
  for (int i = 0; i < 2; i++) {
    if (store.remotes[i].used && sameMac(store.remotes[i].mac, mac)) return i;
  }
  return -1;
}

static bool macConnected(const uint8_t mac[6]) {
  for (int i = 0; i < 2; i++) {
    if (conns[i].used && conns[i].connected && sameMac(conns[i].mac, mac)) return true;
  }
  return false;
}

static bool btnLinked(int team) {
  return store.remotes[team].used && macConnected(store.remotes[team].mac);
}

// NimBLE host task: only queue.
static void onBtnNotify(int s, uint8_t *d, size_t len) {
  if (len != 5 || d[0] != 0xf3 || d[1] != 0x15 || d[2] != 0xf3 || d[3] != 0x01 || d[4] > 1) return;
  uint8_t next = (uint8_t)((bqHead + 1) % 32);
  if (next == bqTail) return;
  memcpy(bq[bqHead].mac, conns[s].mac, 6);
  bq[bqHead].press = d[4];
  bq[bqHead].t = millis();
  __sync_synchronize();
  bqHead = next;
}

static bool popBtn(BtnEv *e) {
  if (bqTail == bqHead) return false;
  *e = bq[bqTail];
  __sync_synchronize();
  bqTail = (uint8_t)((bqTail + 1) % 32);
  return true;
}

static void flushButtonEvents() {
  bqTail = bqHead;
  memset(gest, 0, sizeof(gest));
}

class PanelHooks : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient *, int reason) override { Serial.printf("panel disconnected reason=%d\n", reason); }
};

class BtnHooks : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient *c, int reason) override {
    for (int i = 0; i < 2; i++) {
      if (conns[i].client == c && conns[i].connected) {
        conns[i].connected = false;
        conns[i].dropped = true;
        char mac[18];
        macText(conns[i].mac, mac, sizeof(mac));
        Serial.printf("button %s disconnected reason=%d, will reconnect when it advertises\n", mac, reason);
      }
    }
  }
};

class BtnScanHooks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice *d) override {
    bool holy = d->haveName() && d->getName() == "Holy-IOT";
    uint8_t n = d->getServiceDataCount();
    int batt = -1;
    for (uint8_t i = 0; i < n; i++) {
      if (d->getServiceDataUUID(i) == NimBLEUUID((uint16_t)0x5242)) {
        holy = true;
        std::string sd = d->getServiceData(i);
        if (sd.size() > 1) batt = (uint8_t)sd[1];
      }
    }
    if (!holy) return;
    uint8_t mac[6];
    if (!parseMac(d->getAddress().toString().c_str(), mac)) return;
    cacheRssi(mac, d->getRSSI());
    refreshTeamRssi();
    if (batt >= 0) {
      cacheBatt(mac, batt);
      refreshTeamBatt();
    }
    if (macConnected(mac)) return;
    if (regPhase == 0 && teamOf(mac) < 0) return;  // after pairing, only our two buttons
    if (wantBtn) return;
    portENTER_CRITICAL(&btnMux);
    pendBtn = d->getAddress();
    wantBtn = true;
    portEXIT_CRITICAL(&btnMux);
  }
};

static PanelHooks panelHooks;
static BtnHooks btnHooks;
static BtnScanHooks btnScanHooks;

// Scan only looks for Holy-IOT buttons (the panel connects by address).
// The window stays under 100% so the panel link keeps its airtime.
static void startScan() {
  NimBLEScan *scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(&btnScanHooks, true);
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(60);
  if (!scan->isScanning()) {
    if (!scan->start(0, false, true)) Serial.println("scan start failed");
  }
}

static void connectButton(const NimBLEAddress &a) {
  uint8_t mac[6];
  if (!parseMac(a.toString().c_str(), mac)) return;
  if (macConnected(mac)) return;
  int s = -1;
  for (int i = 0; i < 2 && s < 0; i++) {
    if (conns[i].used && sameMac(conns[i].mac, mac)) s = i;
  }
  for (int i = 0; i < 2 && s < 0; i++) {
    if (!conns[i].connected) s = i;
  }
  if (s < 0) return;
  BtnConn &c = conns[s];
  if (c.client == nullptr) {
    c.client = NimBLEDevice::createClient();
    c.client->setClientCallbacks(&btnHooks, false);
    c.client->setConnectTimeout(5000);
  }
  memcpy(c.mac, mac, 6);
  c.used = true;
  c.dropped = false;
  // 30-50 ms interval (presses stay instant), latency 0, 6.0 s supervision timeout
  // so brief hand/body dips do not drop the link with reason 520.
  c.client->setConnectionParams(24, 40, 0, 600);
  char macs[18];
  macText(mac, macs, sizeof(macs));
  int team = teamOf(mac);
  Serial.printf("button %s (%s) connecting...\n", macs, team >= 0 ? (team == 0 ? "Button 1" : "Button 2") : "new");
  if (!c.client->connect(a, true, false, false)) {
    Serial.printf("button %s connect failed\n", macs);
    return;
  }
  NimBLERemoteService *svc = c.client->getService(NUS_SVC);
  NimBLERemoteCharacteristic *ch = svc ? svc->getCharacteristic(NUS_TX) : nullptr;
  int idx = s;
  if (ch == nullptr || !ch->subscribe(true, [idx](NimBLERemoteCharacteristic *, uint8_t *d, size_t len, bool) { onBtnNotify(idx, d, len); }, true)) {
    Serial.printf("button %s: NUS notify not available, disconnecting\n", macs);
    c.client->disconnect();
    return;
  }
  c.connected = true;
  // No post-connect updateConnParams: the params requested before connect are
  // enough, and a second request right after subscribing can upset some buttons.
  int cr = c.client->getRssi();
  if (cr < 0) cacheRssi(mac, cr);
  refreshTeamRssi();
  Serial.printf("button %s connected + subscribed, rssi %d dBm (advert %d)\n", macs, cr, cachedRssi(mac));
}

// Runs in loop(). Connects one pending button at a time, never while the
// change-sides scroll plays. The panel link is untouched.
static void serviceButtonConnects() {
  if (!wantBtn || swapping) return;
  if (!linked()) {
    wantBtn = false;
    return;
  }
  NimBLEAddress a;
  portENTER_CRITICAL(&btnMux);
  a = pendBtn;
  portEXIT_CRITICAL(&btnMux);
  if (millis() - btnRetryMs < 300) return;
  pauseScan();
  connectButton(a);
  btnRetryMs = millis();
  wantBtn = false;
  startScan();
}

static void logBatteryBars() {
  char line[200];
  int n = 0;
  for (int t = 0; t < 2 && n < 150; t++) {
    const char *st = !store.remotes[t].used ? "not registered" : (!btnLinked(t) ? "OUT OF REACH -> red" : (btnBatt[t] < 0 ? "connected, battery unknown -> dim green" : "connected -> green"));
    n += snprintf(line + n, sizeof(line) - n, "%sx=%d Button %d: %d%% %s", t ? " | " : "", t ? 47 : 0, t + 1, btnBatt[t], st);
  }
  Serial.printf("battery bars: %s\n", line);
}

static void logSignalBars() {
  Serial.printf("signal bars: x=1 Button 1: %d dBm -> %d/10 | x=46 Button 2: %d dBm -> %d/10\n",
                btnRssi[0], rssiLevel(btnRssi[0]), btnRssi[1], rssiLevel(btnRssi[1]));
}

static void printButtonStatus() {
  printRemotes();
  logBatteryBars();
  logSignalBars();
  for (int i = 0; i < 2; i++) {
    char mac[18];
    macText(conns[i].mac, mac, sizeof(mac));
    Serial.printf("link %d: %s %s\n", i, conns[i].used ? mac : "-", conns[i].connected ? "connected" : "down");
  }
  Serial.printf("battery Button 1 %d%% | Button 2 %d%% (from 0x5242 adverts, -1 = not seen)\n", btnBatt[0], btnBatt[1]);
  Serial.printf("panel %s, registration phase %u\n", linked() ? "connected" : "down", regPhase);
}

// 5x7 letters for the "BUTTON n" prompt.
static const uint8_t regB[7] = {0b11110, 0b10001, 0b10001, 0b11110, 0b10001, 0b10001, 0b11110};
static const uint8_t regU[7] = {0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110};
static const uint8_t regT[7] = {0b11111, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100, 0b00100};
static const uint8_t regO[7] = {0b01110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110};
static const uint8_t regN[7] = {0b10001, 0b11001, 0b10101, 0b10101, 0b10011, 0b10001, 0b10001};

static void showRegPrompt(int n) {
  if (!linked()) return;
  Rgb c = (n == 1) ? team1Color : team2Color;
  fillRect(0, 0, PANEL_W, PANEL_H, blackColor);
  const uint8_t *word[6] = {regB, regU, regT, regT, regO, regN};
  for (int i = 0; i < 6; i++) drawGlyph(6 + i * 6, 1, word[i], 7, 5, 1, whiteColor);
  drawGameDigit(19, 9, n, c, 2);
  fillRect(0, 0, 2, PANEL_H, c);
  fillRect(PANEL_W - 2, 0, 2, PANEL_H, c);
  showFrame();
  Serial.printf("REGISTER: press the Holy-IOT button for Button %d (team %d)\n", n, n);
}

static void saveButton(int slot, const uint8_t mac[6]) {
  StoredRemote *r = &store.remotes[slot];
  memset(r, 0, sizeof(*r));
  memcpy(r->mac, mac, 6);
  r->team = slot;
  r->used = 1;
  strncpy(r->name, "Holy-IOT", sizeof(r->name) - 1);
  saveRemotes();
  refreshTeamBatt();
  refreshTeamRssi();
  char macs[18];
  macText(mac, macs, sizeof(macs));
  Serial.printf("REGISTERED Button %d (team %d) mac=%s\n", slot + 1, slot + 1, macs);
}

static void handleRegistration() {
  BtnEv e;
  while (regPhase && popBtn(&e)) {
    if (!e.press) continue;
    if (regPhase == 1) {
      saveButton(0, e.mac);
      regPhase = 2;
      showRegPrompt(2);
    } else if (regPhase == 2) {
      if (sameMac(e.mac, store.remotes[0].mac)) {
        Serial.println("that is Button 1, press the other button");
        continue;
      }
      saveButton(1, e.mac);
      regPhase = 0;
      // Drop any third button that connected during pairing.
      for (int i = 0; i < 2; i++) {
        if (conns[i].connected && teamOf(conns[i].mac) < 0) conns[i].client->disconnect();
      }
      Serial.println("both buttons registered");
    }
  }
}

// Turns queued press/release events into single / double / hold.
// Reads the live connection RSSI for a team. Called from loop(), never from
// the NimBLE notify callback.
static void updatePressRssi(int t) {
  for (int i = 0; i < 2; i++) {
    if (!conns[i].used || !conns[i].connected || !conns[i].client) continue;
    if (memcmp(conns[i].mac, store.remotes[t].mac, 6) != 0) continue;
    int r = conns[i].client->getRssi();
    if (r < 0) {
      btnRssi[t] = (int8_t)r;
      cacheRssi(conns[i].mac, r);
    }
    Serial.printf("Button %d RSSI %d dBm -> %d/10 LEDs\n", t + 1, btnRssi[t], rssiLevel(btnRssi[t]));
    screenDirty = true;
    return;
  }
}

static void drainButtons() {
  if (swapping) return;
  BtnEv e;
  while (popBtn(&e)) {
    int t = teamOf(e.mac);
    if (t < 0) continue;
    if (e.press) updatePressRssi(t);
    Gesture &g = gest[t];
    if (e.press) {
      if ((int32_t)(e.t - swapEndMs) <= 0) {
        // This press cut the change-sides scroll short. It does not score.
        g = Gesture{true, false, true, false, e.t, 0};
        Serial.printf("Button %d press skipped change sides\n", t + 1);
        continue;
      }
      if (demoOn) {
        g = Gesture{true, false, true, false, e.t, 0};
        endDemo();
        continue;
      }
      if (g.pendingSingle && e.t - g.releaseAt <= BTN_DOUBLE_MS) {
        g = Gesture{true, false, true, false, e.t, 0};
        Serial.printf("Button %d DOUBLE -> undo\n", t + 1);
        undoPoint();
        continue;
      }
      g = Gesture{true, false, false, false, e.t, 0};
    } else {
      if (!g.down) continue;
      g.down = false;
      if (g.consumed || g.holdFired) continue;
      g.pendingSingle = true;
      g.releaseAt = e.t;
    }
  }
}

// A link drop while a button was held down must never become a hold
// (deathmatch) or a score. Runs in loop(), even during the change-sides scroll.
static void handleButtonDrops() {
  for (int i = 0; i < 2; i++) {
    if (!conns[i].dropped) continue;
    conns[i].dropped = false;
    for (int t = 0; t < 2; t++) {
      if (!store.remotes[t].used || memcmp(store.remotes[t].mac, conns[i].mac, 6) != 0) continue;
      Gesture &g = gest[t];
      bool wasDown = g.down;
      g.down = false;
      g.holdFired = false;
      g.consumed = true;
      // A single already released before the drop still counts; anything still
      // held is cancelled.
      if (wasDown) g.pendingSingle = false;
      if (wasDown) Serial.printf("Button %d dropped while pressed: press cancelled\n", t + 1);
    }
  }
}

static void buttonTick() {
  handleButtonDrops();
  if (swapping) return;
  uint32_t now = millis();
  static bool wasLinked[2] = {false, false};
  for (int t = 0; t < 2; t++) {
    bool l = btnLinked(t);
    if (l != wasLinked[t]) {
      wasLinked[t] = l;
      screenDirty = true;
      Serial.printf("Button %d %s\n", t + 1, l ? "connected" : "disconnected / out of reach");
      logBatteryBars();
    }
  }
  if (battDirty) {
    battDirty = false;
    logBatteryBars();
    screenDirty = true;
  }
  for (int t = 0; t < 2; t++) {
    Gesture &g = gest[t];
    if (g.down && !btnLinked(t)) {
      g.down = false;
      g.consumed = true;
      g.holdFired = false;
    }
    if (btnLinked(t) && g.down && !g.holdFired && !g.consumed && now - g.pressAt >= BTN_HOLD_MS) {
      g.holdFired = true;
      Serial.printf("Button %d HOLD -> deathmatch toggle\n", t + 1);
      toggleDeathmatch();
    }
    if (g.pendingSingle && now - g.releaseAt > BTN_DOUBLE_MS) {
      g.pendingSingle = false;
      Serial.printf("Button %d SINGLE -> score team %d\n", t + 1, t + 1);
      scorePoint(t);
    }
  }
}

static bool connectPanel() {
  if (linked()) return true;
  writeChar = nullptr;
  if (client == nullptr) {
    client = NimBLEDevice::createClient();
    client->setClientCallbacks(&panelHooks, false);
    client->setConnectTimeout(8000);
  }
  NimBLEAddress address(std::string(PANEL_ADDRESS), BLE_ADDR_PUBLIC);
  Serial.printf("connecting to %s\n", PANEL_ADDRESS);
  if (!client->connect(address, true, false, true)) {
    Serial.println("connect failed. Disconnect the phone and keep the panel powered.");
    return false;
  }
  uint16_t mtu = client->getMTU();
  attPayload = (mtu > 23) ? (uint16_t)(mtu - 3) : 20;
  Serial.printf("MTU %u payload %u\n", mtu, attPayload);

  NimBLERemoteService *service = client->getService(SERVICE_UUID);
  if (service == nullptr) {
    Serial.println("panel service missing");
    client->disconnect();
    return false;
  }
  NimBLERemoteCharacteristic *notifyChar = service->getCharacteristic(NOTIFY_UUID);
  writeChar = service->getCharacteristic(WRITE_UUID);
  if (notifyChar == nullptr || writeChar == nullptr) {
    Serial.println("panel characteristics missing");
    client->disconnect();
    writeChar = nullptr;
    return false;
  }
  if (!notifyChar->subscribe(true, onNotify)) {
    Serial.println("notify subscribe failed");
    client->disconnect();
    writeChar = nullptr;
    return false;
  }
  Serial.println("panel connected");
  return true;
}

static void checkCrc() {
  static const uint8_t ihdr[] = {
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x18, 0x08, 0x02, 0x00, 0x00, 0x00
  };
  uint32_t got = crc32(ihdr, sizeof(ihdr));
  Serial.printf("png crc %s\n", got == 0x339fe98bu ? "ok" : "BAD");
}

static uint8_t demoPhase = 0;
static uint8_t demoStep = 0;
static bool demoHold = false;
static uint32_t demoNext = 0;

static void startDemo() {
  deathMatchMode = false;
  resetAll();
  demoOn = true;
  demoPhase = 0;
  demoStep = 0;
  demoHold = false;
  demoNext = millis() + 700;
  view = VIEW_MAIN;
  screenDirty = true;
  Serial.println("demo");
}

static void showMain() {
  view = VIEW_MAIN;
  screenDirty = true;
}

static void demoTick() {
  if (!demoOn || !linked() || swapping) return;
  if (demoPhase == 8) {
    // Let the final win picture show for a few seconds, then hand over.
    if ((int32_t)(millis() - demoNext) >= 0) endDemo();
    return;
  }
  if (view == VIEW_SETS || view == VIEW_OVER) {
    demoHold = true;
    return;
  }
  if (demoHold) {
    demoHold = false;
    demoNext = millis() + 1800;
    return;
  }
  if (demoNext == 0) demoNext = millis() + 700;
  if ((int32_t)(millis() - demoNext) < 0) return;

  // One rally, then the pictures that are hard to reach in a few points:
  // deuce, advantage, golden point, the clock, a tie-break, and the win.
  static const uint8_t plays[] = {
    0, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1
  };
  if (demoPhase == 0) {
    if (demoStep < sizeof(plays)) {
      Serial.printf("demo rally %u\n", demoStep);
      scorePoint(plays[demoStep++]);
      demoNext = millis() + 2000;
      return;
    }
    demoPhase = 1;
  }
  if (demoPhase == 1) {
    games[0][0] = 3;
    games[1][0] = 2;
    points[0] = points[1] = 3;
    deuceCount = 0;
    advantageTeam = -1;
    inTiebreak = false;
    serveChosen = true;
    showMain();
    Serial.println("demo 40-40");
    demoPhase = 2;
    demoNext = millis() + 2500;
    return;
  }
  if (demoPhase == 2) {
    advantageTeam = 0;
    showMain();
    Serial.println("demo advantage");
    demoPhase = 3;
    demoNext = millis() + 2500;
    return;
  }
  if (demoPhase == 3) {
    advantageTeam = -1;
    deuceCount = 2;
    showMain();
    Serial.println("demo golden point");
    demoPhase = 4;
    demoNext = millis() + 2500;
    return;
  }
  if (demoPhase == 4) {
    Serial.println("demo golden point won");
    scorePoint(0);
    demoPhase = 5;
    demoNext = millis() + 1800;
    return;
  }
  if (demoPhase == 5) {
    toggleDeathmatch();
    scorePoint(0);
    scorePoint(0);
    scorePoint(1);
    Serial.println("demo deathmatch");
    demoPhase = 6;
    demoNext = millis() + 5000;
    return;
  }
  if (demoPhase == 6) {
    deathMatchMode = false;
    resetAll();
    sets[0] = 1;
    sets[1] = 1;
    games[0][0] = 6;
    games[1][0] = 6;
    points[0] = 5;
    points[1] = 6;
    inTiebreak = true;
    serveChosen = true;
    serveTeam = 1;
    servePlayer[0] = 0;
    servePlayer[1] = 0;
    showMain();
    Serial.println("demo tiebreak 5-6");
    demoPhase = 7;
    demoNext = millis() + 3000;
    return;
  }
  if (demoPhase == 7) {
    Serial.println("demo tiebreak won");
    scorePoint(1);
    demoPhase = 8;
    demoNext = millis() + 5000;
    Serial.println("demo done");
  }
}

static void blitAA(int x, int y, const AAGlyph *g, Rgb color) {
  const uint8_t *px = g->px;
  for (uint8_t row = 0; row < g->h; row++) {
    for (uint8_t col = 0; col < g->w; col++) {
      uint8_t a = px[row * g->w + col];
      if (a < 16) continue;
      setPx(x + col, y + row, Rgb{
        (uint8_t)((uint16_t)color.r * a / 255),
        (uint8_t)((uint16_t)color.g * a / 255),
        (uint8_t)((uint16_t)color.b * a / 255)
      });
    }
  }
}

static void drawSlotDigit(int x, int y, int digit, Rgb color) {
  if (digit < 0) digit = 0;
  if (digit > 9) digit = 9;
  const AAGlyph *g = &aa_soft_point[digit];
  blitAA(x + (6 - g->w) / 2, y, g, color);
}

// Small rounded digits. The two scores sit centred as a pair, and the
// clock sits centred underneath.
static void drawDeathmatch() {
  int p0 = points[0];
  int p1 = points[1];
  if (p0 < 0) p0 = 0;
  if (p0 > 99) p0 = 99;
  if (p1 < 0) p1 = 0;
  if (p1 > 99) p1 = 99;

  const int slot = 6;
  const int gap = 1;
  const int pair = slot + gap + slot;
  const int between = 8;
  int x = (PANEL_W - (pair + between + pair)) / 2;
  const int yScore = 2;
  drawSlotDigit(x, yScore, p0 / 10, deathTeam1Color);
  drawSlotDigit(x + slot + gap, yScore, p0 % 10, deathTeam1Color);
  x += pair + between;
  drawSlotDigit(x, yScore, p1 / 10, deathTeam2Color);
  drawSlotDigit(x + slot + gap, yScore, p1 % 10, deathTeam2Color);

  int m = dmSeconds / 60;
  int sec = dmSeconds % 60;
  if (m > 99) m = 99;
  const int colon = 3;
  int tx = (PANEL_W - (pair + colon + pair)) / 2;
  const int yTime = 14;
  drawSlotDigit(tx, yTime, m / 10, greenColor);
  drawSlotDigit(tx + slot + gap, yTime, m % 10, greenColor);
  int cx = tx + pair;
  setPx(cx, yTime + 2, greenColor);
  setPx(cx + 1, yTime + 2, greenColor);
  setPx(cx, yTime + 5, greenColor);
  setPx(cx + 1, yTime + 5, greenColor);
  int sx = tx + pair + colon;
  drawSlotDigit(sx, yTime, sec / 10, greenColor);
  drawSlotDigit(sx + slot + gap, yTime, sec % 10, greenColor);
}

static const AAGlyph *softBig(char c) {
  if (c >= '0' && c <= '9') return &aa_soft_big[c - '0'];
  if (c == 'A') return &aa_soft_big_A;
  if (c == 'D') return &aa_soft_big_D;
  if (c == 'S') return &aa_soft_big_S;
  if (c == 'P') return &aa_soft_big_P;
  return nullptr;
}

static void drawBigPoints(int team, Rgb color) {
  const char *text = pointStr(team);
  const AAGlyph *gs[2];
  int n = 0;
  for (int i = 0; text[i] != '\0' && n < 2; i++) {
    const AAGlyph *g = softBig(text[i]);
    if (g) gs[n++] = g;
  }
  int total = 0;
  for (int i = 0; i < n; i++) total += gs[i]->w;
  if (n > 1) total += 1;
  const int innerX = team * 24 + 2;
  const int innerW = 20;
  int x = innerX + (innerW - total) / 2;
  if (x < innerX) x = innerX;
  for (int i = 0; i < n; i++) {
    blitAA(x, (13 - gs[i]->h) / 2, gs[i], color);
    x += gs[i]->w + 1;
  }
}

static void drawSetRow(int team) {
  const int innerX = team * 24 + 2;
  for (int set = 0; set < 3; set++) {
    int digit = games[team][set];
    if (digit < 0) digit = 0;
    if (digit > 9) digit = 9;
    const AAGlyph *g = &aa_soft_point[digit];
    int x = innerX + set * 7 + (6 - g->w) / 2;
    blitAA(x, 16, g, setScoreColor(team, set));
  }
}

static void printHelp() {
  Serial.println("keys: 1 score team1 | 2 score team2 | u undo | r reset | d deathmatch | c colour | g demo | x clear buttons + re-pair | p buttons | s button status");
}

static void pollSerial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r' || c == ' ') continue;
    if (c == 'g' || c == 'G') {
      startDemo();
      return;
    }
    if (c == '1' || c == '2' || c == 'u' || c == 'U' || c == 'r' || c == 'R' || c == 'd' || c == 'D') {
      demoOn = false;
    }
    if (c == '1') scorePoint(0);
    else if (c == '2') scorePoint(1);
    else if (c == 'u' || c == 'U') undoPoint();
    else if (c == 'r' || c == 'R') {
      bool dm = deathMatchMode;
      resetAll();
      deathMatchMode = dm;
      if (dm) {
        dmStartTime = millis();
        dmSeconds = 0;
      }
      screenDirty = true;
      Serial.println("reset");
    } else if (c == 'd' || c == 'D') toggleDeathmatch();
    else if (c == 'c' || c == 'C') {
      colorMode = (colorMode + 1) % NUM_COLOR_MODES;
      view = VIEW_MAIN;
      screenDirty = true;
      Serial.printf("colour %u\n", colorMode);
    } else if (c == 'x' || c == 'X') clearRemotes();
    else if (c == 'p' || c == 'P') printRemotes();
    else if (c == 's' || c == 'S') printButtonStatus();
    else if (c == '?') printHelp();
  }
}

static void handleBootButton() {
  static bool seenHigh = false;
  static bool down = false;
  static uint32_t downAt = 0;
  bool pressed = digitalRead(BOOT_PIN) == LOW;
  if (!seenHigh) {
    if (!pressed) seenHigh = true;
    return;
  }
  if (pressed && !down) {
    down = true;
    downAt = millis();
  }
  if (!pressed && down) {
    uint32_t held = millis() - downAt;
    down = false;
    if (held >= CLEAR_HOLD_MS) clearRemotes();
    else if (held >= DEATHMATCH_HOLD_MS) toggleDeathmatch();
    else if (held >= 50) {
      colorMode = (colorMode + 1) % NUM_COLOR_MODES;
      view = VIEW_MAIN;
      screenDirty = true;
      Serial.printf("colour %u\n", colorMode);
    }
  }
}

static void drainBeacons() {
  if (swapping) return;
#if USE_IBEACON_BUTTONS
  Action a;
  while (popAction(&a)) handleBeacon(&a);
#endif
}

static void pumpScreen() {
  if (!linked() || swapping) return;
  if (!screenDirty) return;
  if (view == VIEW_OVER && animateOver) {
    Rgb win = (winner == 0) ? team1Color : team2Color;
    for (int offset = 0; offset < 4; offset++) {
      drawBackground();
      drawMarch(offset, win);
      drawSideScore(0, scoreColor(0));
      drawSideScore(1, scoreColor(1));
      if (!showFrame()) return;
      delay(40);
    }
    animateOver = false;
    screenDirty = false;
    return;
  }
  if (view == VIEW_SETS) renderSets();
  else if (view == VIEW_OVER) {
    drawBackground();
    drawBorder((winner == 0) ? team1Color : team2Color);
    drawSideScore(0, scoreColor(0));
    drawSideScore(1, scoreColor(1));
  } else {
    renderMain();
  }
  if (showFrame()) screenDirty = false;
}

void setup() {
  pinMode(BOOT_PIN, INPUT_PULLUP);
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println("=== Padel Scoreboard 24x48 ===");
  checkCrc();
  printHelp();
  loadRemotes();
  printRemotes();
  NimBLEDevice::init("padel-24x48");
  Serial.printf("chip: %s rev %d, %d MB flash\n", ESP.getChipModel(), ESP.getChipRevision(),
                (int)(ESP.getFlashChipSize() / (1024 * 1024)));
  bool pwrOk = NimBLEDevice::setPower(BLE_TX_DBM);
  Serial.printf("BLE TX power: set +%d dBm %s, now %d dBm (connections %d dBm)\n", BLE_TX_DBM, pwrOk ? "ok" : "FAILED",
                NimBLEDevice::getPower(), NimBLEDevice::getPower(NimBLETxPowerType::Connection));
  NimBLEDevice::setMTU(517);
  if (!(store.remotes[0].used && store.remotes[1].used)) regPhase = 1;
  startScan();
#if USE_IBEACON_BUTTONS
  Serial.println("scanning for iBeacon buttons. Press one, then the other.");
#endif
  resetAll();
  screenDirty = true;
}

static bool booted = false;

void loop() {
  handleBootButton();
  pollSerial();
  if (!demoOn) drainBeacons();

  if (!linked()) {
    pauseScan();
    bool ok = connectPanel();
    startScan();
    if (!ok) {
      delay(2000);
      return;
    }
    if (regPhase) showRegPrompt(regPhase);
  }

  serviceButtonConnects();
  if (regPhase) {
    handleRegistration();
    delay(20);
    return;
  }
  if (!booted) {
    // Logo / intro, then a clean 0-0. A Holy-IOT press (or BOOT / serial key)
    // stops the logo right away and goes to the score screen. The skip press is
    // dropped (flushButtonEvents clears queued presses and gesture state, and a
    // later release of a held skip press is ignored because nothing is down).
    bool introDone = playFrames(0, kIntroCount, true);
    booted = true;
    if (!introDone) Serial.println("logo skipped by press");
    flushButtonEvents();
    view = VIEW_MAIN;
    screenDirty = true;
  }
  drainButtons();
  buttonTick();

  // Restart only if the controller has dropped the scan. Stopping a live
  // scan is what made button presses disappear.
  static uint32_t lastListen = 0;
  static uint32_t lastRestart = 0;
  if (!swapping) {
#if USE_IBEACON_BUTTONS
    NimBLEScan *scan = NimBLEDevice::getScan();
    if (!scan->isScanning() && millis() - lastRestart > 1000) {
      lastRestart = millis();
      Serial.println("scan stopped, restarting");
      startScan();
    }
    if (lastListen == 0 || millis() - lastListen > 10000) {
      lastListen = millis();
      Serial.printf("listening scan=%d\n", scan->isScanning() ? 1 : 0);
    }
#endif
  }

  if (deathMatchMode && view == VIEW_MAIN && !swapping) {
    unsigned long elapsed = (millis() - dmStartTime) / 1000UL;
    int elapsedSec = (elapsed > DM_MAX_SECONDS) ? DM_MAX_SECONDS : (int)elapsed;
    if (elapsedSec != dmSeconds) {
      dmSeconds = elapsedSec;
      screenDirty = true;
    }
  }

  // Set scores hold for 5s. A side change then plays the green bar.
  if (view == VIEW_SETS && (long)(millis() - phaseUntil) >= 0) {
    finishSideSwap();
    view = VIEW_MAIN;
    screenDirty = true;
  }

  if (booted) demoTick();
  pumpScreen();
  delay(20);
}
