// ===============================================
// Padel Scoreboard 24x48 v1.2 rules on the iPixel panel - ESP32-C6
//
// The rules, serve dots, colour cycle, deathmatch clock, and PADEL PIXEL
// boot match the wide 8x32 board. This build does not use ESP-NOW.
// Score buttons are iBeacons. The first two that show up are stored in
// flash (NVS) as team 1 and team 2 and kept across reboots.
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

#include <BLEDevice.h>
#include <Preferences.h>
#include "frames.h"

static const char *PANEL_ADDRESS = "c5:f5:fa:e7:ab:a9";
static const char *WRITE_UUID = "0000fa02-0000-1000-8000-00805f9b34fb";
static const char *NOTIFY_UUID = "0000fa03-0000-1000-8000-00805f9b34fb";
static const char *SERVICE_UUID = "000000fa-0000-1000-8000-00805f9b34fb";

#define PANEL_W 48
#define PANEL_H 24
#define BOOT_PIN 9
#define HISTORY_LEN 16
#define PRESS_GAP_MS 500
#define BURST_GAP_MS 3000
#define CLEAR_HOLD_MS 5000
#define DEATHMATCH_HOLD_MS 1000
#define DM_MAX_SECONDS 3600
#define STORE_MAGIC 0x24344801u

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
};

struct Seen {
  uint8_t mac[6];
  uint16_t minor;
  uint32_t lastMs;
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

static View view = VIEW_MAIN;
static bool screenDirty = true;
static bool animateOver = false;
static unsigned long phaseUntil = 0;
static bool needSideSwap = false;
static bool swapping = false;

static uint8_t fb[PANEL_H * PANEL_W * 3];
static Store store;
static Preferences prefs;

static BLEClient *client = nullptr;
static BLERemoteCharacteristic *writeChar = nullptr;
static uint16_t attPayload = 20;
static volatile bool gotAck = false;
static volatile uint8_t ackStatus = 0xff;

static Action actionQ[8];
static volatile uint8_t qHead = 0;
static volatile uint8_t qTail = 0;
static Seen seen[32];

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

static void fillAll(Rgb color) {
  for (int i = 0; i < PANEL_W * PANEL_H; i++) {
    fb[i * 3] = color.r;
    fb[i * 3 + 1] = color.g;
    fb[i * 3 + 2] = color.b;
  }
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
    static char buf[3];
    sprintf(buf, "%02d", points[team]);
    return buf;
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

static void drawSideScore(int team, Rgb color) {
  int origin = team * (PANEL_W / 2);
  int game = games[team][currentSet];
  if (game < 0) game = 0;
  if (game > 9) game = 9;
  drawGameDigit(origin + 7, 0, game, color, 2);
  drawSmallText(origin + 5, 15, pointStr(team), color, 2);
}

static void drawClock(int y) {
  int m = dmSeconds / 60;
  int s = dmSeconds % 60;
  if (m > 99) m = 99;
  const int digitW = 6;
  const int gap = 2;
  int x = 7;
  if (m >= 10) drawSmallChar(x, y, '0' + (m / 10), greenColor, 2);
  x += digitW + gap;
  drawSmallChar(x, y, '0' + (m % 10), greenColor, 2);
  x += digitW + gap;
  setPx(x, y + 3, greenColor);
  setPx(x + 1, y + 3, greenColor);
  setPx(x, y + 7, greenColor);
  setPx(x + 1, y + 7, greenColor);
  x += 2 + gap;
  drawSmallChar(x, y, '0' + (s / 10), greenColor, 2);
  x += digitW + gap;
  drawSmallChar(x, y, '0' + (s % 10), greenColor, 2);
}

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

static void drawSetScores() {
  for (int team = 0; team < 2; team++) {
    int origin = team * (PANEL_W / 2) + 1;
    for (int set = 0; set < 3; set++) {
      int digit = games[team][set];
      if (digit < 0) digit = 0;
      if (digit > 9) digit = 9;
      drawSmallChar(origin + set * 8, 7, '0' + digit, setScoreColor(team, set), 2);
    }
  }
}

static void renderMain() {
  drawBackground();
  if (deathMatchMode) {
    int p0 = points[0];
    int p1 = points[1];
    if (p0 < 0) p0 = 0;
    if (p0 > 99) p0 = 99;
    if (p1 < 0) p1 = 0;
    if (p1 > 99) p1 = 99;
    char left[3];
    char right[3];
    sprintf(left, "%02d", p0);
    sprintf(right, "%02d", p1);
    drawSmallText(5, 1, left, deathTeam1Color, 2);
    drawSmallText(29, 1, right, deathTeam2Color, 2);
    drawClock(13);
  } else {
    drawSideScore(0, scoreColor(0));
    drawSideScore(1, scoreColor(1));
    drawServeDots();
  }
  drawPairMarks();
}

static void renderSets(bool greenBorder) {
  drawBackground();
  drawSetScores();
  if (greenBorder) drawBorder(greenColor);
  drawServeDots();
  drawPairMarks();
}

static void onNotify(BLERemoteCharacteristic *, uint8_t *data, size_t length, bool) {
  if (length >= 5 && data[2] == 0x02 && data[3] == 0x00) {
    ackStatus = data[4];
    gotAck = true;
  }
}

static void pauseScan() {
  BLEScan *scan = BLEDevice::getScan();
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

  pauseScan();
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
  startScan();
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

static void playFrames(int begin, int count) {
  for (int i = 0; i < count; i++) {
    if (!linked()) return;
    const AnimFrame &frame = kFrames[begin + i];
    sendPngBytes(frame.png, frame.len);
    if (frame.holdMs) delay(frame.holdMs);
  }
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

static void flashTeam(int team) {
  if (!linked()) return;
  fillAll((team == 0) ? team1Color : team2Color);
  showFrame();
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

static void finishSideSwap() {
  if (!needSideSwap) return;
  needSideSwap = false;
  swapping = true;
  playFrames(12, 11);
  swapping = false;
  view = VIEW_MAIN;
}

static void scorePoint(int team) {
  if (matchOver || team < 0 || team > 1) return;
  finishSideSwap();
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
  flashTeam(team);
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
    char uuid[48];
    macText(store.remotes[i].mac, mac, sizeof(mac));
    uuidText(store.remotes[i].uuid, uuid, sizeof(uuid));
    Serial.printf("remote team %d mac=%s major=%u minor=%u uuid=%s\n",
                  i + 1, mac, store.remotes[i].major, store.remotes[i].minor, uuid);
  }
  if (count == 0) Serial.println("no remotes paired. Press each iBeacon once.");
  else Serial.printf("paired %d/2\n", count);
}

static void clearRemotes() {
  memset(&store, 0, sizeof(store));
  store.magic = STORE_MAGIC;
  saveRemotes();
  screenDirty = true;
  Serial.println("paired remotes cleared");
}

static int matchRemote(const Action *a) {
  int loose = -1;
  int looseCount = 0;
  for (int i = 0; i < 2; i++) {
    StoredRemote *r = &store.remotes[i];
    if (!r->used) continue;
    if (sameMac(r->mac, a->mac)) return i;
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
  saveRemotes();
  char mac[18];
  char uuid[48];
  macText(a->mac, mac, sizeof(mac));
  uuidText(a->uuid, uuid, sizeof(uuid));
  Serial.printf("PAIRED team %d mac=%s major=%u minor=%u tx=%d uuid=%s\n",
                slot + 1, mac, a->major, a->minor, a->tx, uuid);
  screenDirty = true;
}

static void handleBeacon(const Action *a) {
  int slot = matchRemote(a);
  if (slot < 0) {
    if (!store.remotes[0].used) slot = 0;
    else if (!store.remotes[1].used) slot = 1;
    else {
      char mac[18];
      macText(a->mac, mac, sizeof(mac));
      Serial.printf("iBeacon ignored (already paired) mac=%s major=%u minor=%u\n",
                    mac, a->major, a->minor);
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

static bool isPanel(const uint8_t mac[6]) {
  static const uint8_t panel[6] = {0xc5, 0xf5, 0xfa, 0xe7, 0xab, 0xa9};
  return sameMac(mac, panel);
}

static bool fillIBeacon(const uint8_t *m, size_t len, size_t i, Action *a) {
  if (len < i + 21) return false;
  memcpy(a->uuid, m + i, 16);
  a->major = (uint16_t)((m[i + 16] << 8) | m[i + 17]);
  a->minor = (uint16_t)((m[i + 18] << 8) | m[i + 19]);
  a->tx = (int8_t)m[i + 20];
  return true;
}

// Classic iBeacon is company 0x004C, type 0x02, length 0x15, then uuid/major/minor.
// Also accept that layout anywhere in the manufacturer bytes. Some buttons
// do not use the Apple company id.
static bool parseIBeacon(const uint8_t *m, size_t len, Action *a) {
  if (len >= 25 && m[0] == 0x4c && m[1] == 0x00 && m[2] == 0x02 && m[3] == 0x15) {
    return fillIBeacon(m, len, 4, a);
  }
  for (size_t i = 0; i + 23 <= len; i++) {
    if (m[i] == 0x02 && m[i + 1] == 0x15 && fillIBeacon(m, len, i + 2, a)) return true;
  }
  return false;
}

static Seen *touchSeen(const uint8_t mac[6], uint32_t now, uint32_t *gapOut, bool *firstOut) {
  Seen *freeSlot = nullptr;
  Seen *oldest = &seen[0];
  for (int i = 0; i < 32; i++) {
    if (!seen[i].used) {
      if (!freeSlot) freeSlot = &seen[i];
      continue;
    }
    if (sameMac(seen[i].mac, mac)) {
      *gapOut = now - seen[i].lastMs;
      *firstOut = false;
      seen[i].lastMs = now;
      return &seen[i];
    }
    if (seen[i].lastMs < oldest->lastMs) oldest = &seen[i];
  }
  Seen *slot = freeSlot ? freeSlot : oldest;
  memset(slot, 0, sizeof(*slot));
  memcpy(slot->mac, mac, 6);
  slot->used = 1;
  slot->lastMs = now;
  *gapOut = 0;
  *firstOut = true;
  return slot;
}

static void handleAdvert(BLEAdvertisedDevice &dev) {
  uint8_t mac[6];
  if (!parseMac(dev.getAddress().toString().c_str(), mac)) return;
  if (isPanel(mac)) return;

  // Walk the raw advert on the stack. Parsing it into Strings here was
  // filling the heap and aborting the BLE host task.
  uint8_t raw[31];
  size_t mlen = 0;
  char name[20];
  name[0] = '\0';
  const uint8_t *payload = dev.getPayload();
  size_t plen = dev.getPayloadLength();
  size_t i = 0;
  while (payload && i + 1 < plen) {
    uint8_t field = payload[i];
    if (field == 0 || i + 1 + field > plen) break;
    uint8_t type = payload[i + 1];
    const uint8_t *data = payload + i + 2;
    uint8_t dlen = field - 1;
    if (type == 0xFF && dlen <= sizeof(raw)) {
      memcpy(raw, data, dlen);
      mlen = dlen;
    } else if ((type == 0x08 || type == 0x09) && dlen < sizeof(name)) {
      memcpy(name, data, dlen);
      name[dlen] = '\0';
    }
    i += 1 + field;
  }

  uint32_t now = millis();
  uint32_t gap = 0;
  bool first = false;
  Seen *slot = touchSeen(mac, now, &gap, &first);

  Action beacon;
  memset(&beacon, 0, sizeof(beacon));
  if (mlen && parseIBeacon(raw, mlen, &beacon)) {
    bool minorChanged = slot->haveMinor && slot->minor != beacon.minor;
    slot->haveMinor = 1;
    slot->minor = beacon.minor;
    if (!(first || gap >= PRESS_GAP_MS || minorChanged)) return;
    memcpy(beacon.mac, mac, 6);
    beacon.rssi = (int8_t)dev.getRSSI();
    char macs[18];
    char uuid[48];
    macText(mac, macs, sizeof(macs));
    uuidText(beacon.uuid, uuid, sizeof(uuid));
    Serial.printf("IBEACON mac=%s rssi=%d major=%u minor=%u tx=%d uuid=%s\n",
                  macs, dev.getRSSI(), beacon.major, beacon.minor, beacon.tx, uuid);
    if (!pushAction(beacon)) Serial.println("iBeacon queue full");
    return;
  }

  // Steady phones advertise every second or two. Only log a return after a
  // real gap, and only when it is close enough to be a button in the hand.
  if (!first && (gap < BURST_GAP_MS || dev.getRSSI() < -70)) return;
  char macs[18];
  macText(mac, macs, sizeof(macs));
  Serial.printf("%s mac=%s rssi=%d name=%s mfg=",
                first ? "NEW" : "BURST", macs, dev.getRSSI(), name[0] ? name : "-");
  size_t show = mlen > 12 ? 12 : mlen;
  for (size_t n = 0; n < show; n++) Serial.printf("%02x", raw[n]);
  if (!mlen) Serial.print("-");
  Serial.println();
}

class ScanHooks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice advertisedDevice) override { handleAdvert(advertisedDevice); }
};

class PanelHooks : public BLEClientCallbacks {
  void onDisconnect(BLEClient *) override { Serial.println("panel disconnected"); }
};

static ScanHooks scanHooks;
static PanelHooks panelHooks;

static void startScan() {
  BLEScan *scan = BLEDevice::getScan();
  // Passive scan. iBeacon data is in the advert itself. Active scan was
  // keeping unfinished devices on the heap until the controller aborted.
  scan->setAdvertisedDeviceCallbacks(&scanHooks, true, false);
  scan->setActiveScan(false);
  scan->setInterval(120);
  scan->setWindow(40);
  if (!scan->isScanning()) {
    if (!scan->start(0, nullptr, true)) Serial.println("scan start failed");
  }
}

static bool connectPanel() {
  if (linked()) return true;
  writeChar = nullptr;
  if (client == nullptr) {
    client = BLEDevice::createClient();
    client->setClientCallbacks(&panelHooks);
  }
  BLEAddress address(PANEL_ADDRESS);
  Serial.printf("connecting to %s\n", PANEL_ADDRESS);
  if (!client->connect(address, 0, 8000)) {
    Serial.println("connect failed. Disconnect the phone and keep the panel powered.");
    return false;
  }
  if (!client->setMTU(517)) {
    Serial.printf("MTU request failed, current %u\n", client->getMTU());
  }
  uint16_t mtu = client->getMTU();
  attPayload = (mtu > 23) ? (uint16_t)(mtu - 3) : 20;
  Serial.printf("MTU %u payload %u\n", mtu, attPayload);

  BLERemoteService *service = client->getService(SERVICE_UUID);
  if (service == nullptr) {
    Serial.println("panel service missing");
    client->disconnect();
    return false;
  }
  BLERemoteCharacteristic *notifyChar = service->getCharacteristic(NOTIFY_UUID);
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

static void printHelp() {
  Serial.println("keys: 1 score team1 | 2 score team2 | u undo | r reset | d deathmatch | c colour | x clear pairs | p pairs");
}

static void pollSerial() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r' || c == ' ') continue;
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
  Action a;
  while (popAction(&a)) handleBeacon(&a);
}

static void pumpScreen() {
  if (!linked() || swapping) return;
  if (!screenDirty) return;
  if (view == VIEW_OVER && animateOver) {
    Rgb win = (winner == 0) ? team1Color : team2Color;
    for (int offset = 0; offset < 4; offset++) {
      drawBackground();
      drawSetScores();
      drawMarch(offset, win);
      if (!showFrame()) return;
      delay(40);
    }
    animateOver = false;
    screenDirty = false;
    return;
  }
  if (view == VIEW_SETS) renderSets(true);
  else if (view == VIEW_OVER) {
    drawBackground();
    drawSetScores();
    drawBorder((winner == 0) ? team1Color : team2Color);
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
  BLEDevice::init("padel-24x48");
  startScan();
  Serial.println("scanning for iBeacon buttons");
  resetAll();
  screenDirty = true;
}

static bool booted = false;

void loop() {
  handleBootButton();
  pollSerial();
  drainBeacons();

  if (!linked()) {
    pauseScan();
    bool ok = connectPanel();
    startScan();
    if (!ok) {
      delay(2000);
      return;
    }
    if (!booted) {
      playFrames(0, 12);
      booted = true;
      view = VIEW_MAIN;
      screenDirty = true;
    }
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

  pumpScreen();
  delay(20);
}
