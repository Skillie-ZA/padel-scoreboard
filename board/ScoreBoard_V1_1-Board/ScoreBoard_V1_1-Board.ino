// ===============================================
// Padel Scoreboard V1.1 - ESP32-C6 Main Board
// Based on V2.0 + v1.1 remote protocol
// GPIO 6 = WS2812 matrix | GPIO 7 = mode button
// GPIO 23 = LED driver EN (held HIGH) | GPIO 0 = battery ADC
// Board button: <1s = cycle score colors | 1-3s = deathmatch | 3s+ = blackout
// Serve: two yellow dots on the outer column of the serving side.
//   Player 1 is the top two pixels. Player 2 is the pair between the game and the points.
//   At 0-0 the first score press only starts that side's player 1. It does not add a point.
//   Service then changes each game. In a tie-break the due server serves one point,
//   then each player serves two in the same order.
// Blackout keeps ESP-NOW up. One yellow/green pixel hops; the rest of the matrix is off.
// No deep sleep or Wi-Fi power save.
// Color modes: 0 teams-on-black | 1 white on blue/red | 2 teams | 3 yellow | 4 red | 5 white on black
// ESP-NOW: 0 score, 1 undo, 99 reset, 100 battery, 101 sleep, 102 deathmatch
// Wi-Fi STA MAC is this chip's own address, printed on Serial at boot.
// Remotes stay paired to whichever board they were hardcoded for.
// ===============================================

#include <FastLED.h>
#include <WiFi.h>
#include <esp_now.h>

#define LED_PIN 6
#define BUTTON_PIN 7
#define DRIVER_EN_PIN 23
#define BATTERY_PIN 0
#define NUM_LEDS 256
#define MATRIX_WIDTH 16
#define MATRIX_HEIGHT 16
#define BRIGHTNESS 64
#define ZIGZAG true
#define MIRROR true
#define REVERSE_FONT_BITS true

#define REMOTE_BATTERY_LEFT_X 0
#define BOARD_BATTERY_X 5
#define REMOTE_BATTERY_RIGHT_X 11
#define BATTERY_READ_INTERVAL 60000
#define DEATHMATCH_HOLD_MS 1000
#define BLACKOUT_HOLD_MS 3000
#define BLACKOUT_HOP_MS 500
#define DM_MAX_SECONDS 3600         // 60 minutes

// Colour cycle (digits / background):
// 0 blue|red on black, 1 white on blue|red, 2 blue|red on blue|red,
// 3 yellow on blue|red, 4 red on blue|red, 5 white on black
#define COLOR_MODE_TEAMS_BLACK 0
#define COLOR_MODE_WHITE 1
#define COLOR_MODE_TEAMS 2
#define COLOR_MODE_YELLOW 3
#define COLOR_MODE_RED 4
#define COLOR_MODE_WHITE_BLACK 5
#define NUM_COLOR_MODES 6

CRGB leds[NUM_LEDS];
CRGB team1Color = CRGB(0, 30, 255);
CRGB team2Color = CRGB(255, 10, 20);
CRGB deathTeam1Color = CRGB(100, 0, 255);
CRGB deathTeam2Color = CRGB(255, 80, 0);
CRGB fadedTeam1 = CRGB(0, 4, 15);
CRGB fadedTeam2 = CRGB(15, 1, 3);
CRGB dimTeam1 = CRGB(0, 12, 45);
CRGB dimTeam2 = CRGB(30, 5, 8);
CRGB dimWhite = CRGB(30, 30, 30);
CRGB warmWhite = CRGB(255, 240, 200);
CRGB greenColor = CRGB::Green;
CRGB yellowColor = CRGB::Yellow;
CRGB orangeColor = CRGB::Orange;
CRGB whiteColor = CRGB::White;
CRGB blackColor = CRGB::Black;

// PADEL PIXEL animation assets
CRGB colors[7] = {CRGB::Cyan, CRGB::Yellow, CRGB::Purple, CRGB::Green, CRGB::Red, CRGB::Blue, CRGB::Orange};

const uint8_t letterP_5x3[5][3] = {{1,1,1},{1,0,1},{1,1,1},{1,0,0},{1,0,0}};
const uint8_t letterA_5x3[5][3] = {{0,1,0},{1,0,1},{1,1,1},{1,0,1},{1,0,1}};
const uint8_t letterD_5x3[5][3] = {{1,1,0},{1,0,1},{1,0,1},{1,0,1},{1,1,0}};
const uint8_t letterE_5x3[5][3] = {{1,1,1},{1,0,0},{1,1,0},{1,0,0},{1,1,1}};
const uint8_t letterL_5x3[5][3] = {{1,0,0},{1,0,0},{1,0,0},{1,0,0},{1,1,1}};
const uint8_t letterI_5x3[5][3] = {{1,1,1},{0,1,0},{0,1,0},{0,1,0},{1,1,1}};
const uint8_t letterX_5x3[5][3] = {{1,0,1},{1,0,1},{0,1,0},{1,0,1},{1,0,1}};

const uint8_t (*lettersTopPadel[5])[3] = {letterP_5x3, letterA_5x3, letterD_5x3, letterE_5x3, letterL_5x3};
const uint8_t (*lettersBottomPixel[5])[3] = {letterP_5x3, letterI_5x3, letterX_5x3, letterE_5x3, letterL_5x3};

// Scoreboard fonts
const uint8_t smallFont[10][5] = {
  {0b111,0b101,0b101,0b101,0b111},{0b010,0b110,0b010,0b010,0b111},
  {0b111,0b001,0b111,0b100,0b111},{0b111,0b001,0b111,0b001,0b111},
  {0b101,0b101,0b111,0b001,0b001},{0b111,0b100,0b111,0b001,0b111},
  {0b111,0b100,0b111,0b101,0b111},{0b111,0b001,0b001,0b001,0b001},
  {0b111,0b101,0b111,0b101,0b111},{0b111,0b101,0b111,0b001,0b111}
};

const uint8_t smallA[5] = {0b111,0b101,0b111,0b101,0b101};
const uint8_t smallD[5] = {0b110,0b101,0b101,0b101,0b110};
const uint8_t smallS[5] = {0b111,0b100,0b111,0b001,0b111};
const uint8_t smallP[5] = {0b111,0b101,0b111,0b100,0b100};
const uint8_t smallDash[5] = {0b000,0b000,0b011,0b000,0b000};

const uint8_t largeDigits[10][9] = {
  {0b01110,0b10001,0b10011,0b10101,0b11001,0b10001,0b10001,0b10001,0b01110},
  {0b00100,0b01100,0b00100,0b00100,0b00100,0b00100,0b00100,0b00100,0b01110},
  {0b01110,0b10001,0b00001,0b00001,0b00010,0b00100,0b01000,0b10000,0b11111},
  {0b01110,0b10001,0b00001,0b00001,0b00110,0b00001,0b00001,0b10001,0b01110},
  {0b00010,0b00110,0b01010,0b10010,0b10010,0b11111,0b00010,0b00010,0b00010},
  {0b11111,0b10000,0b10000,0b11110,0b00001,0b00001,0b00001,0b10001,0b01110},
  {0b01110,0b10001,0b10000,0b10000,0b11110,0b10001,0b10001,0b10001,0b01110},
  {0b11111,0b00001,0b00001,0b00001,0b00010,0b00100,0b01000,0b10000,0b10000},
  {0b01110,0b10001,0b10001,0b10001,0b01110,0b10001,0b10001,0b10001,0b01110},
  {0b01110,0b10001,0b10001,0b10001,0b01111,0b00001,0b00001,0b10001,0b01110}
};

// Variables
int points[2] = {0,0};
int deuceCount = 0;
int advantageTeam = -1;
bool inTiebreak = false;
int games[2][3] = {{0}};
int currentSet = 0;
int sets[2] = {0,0};
bool matchOver = false;
int winner = -1;

bool deathMatchMode = false;
bool blackout = false;
int blackoutX = 0;
int blackoutY = 0;
bool blackoutGreen = false;
unsigned long lastBlackoutHop = 0;
uint8_t colorMode = COLOR_MODE_TEAMS_BLACK;
int serveTeam = 0;
int servePlayer[2] = {0, 0};
bool serveChosen = false;
unsigned long dmStartTime = 0;
int dmSeconds = 0;

long lastBatteryTime[2] = {0,0};
int batteryPercent[2] = {-1,-1};
bool remoteSleep[2] = {false,false};
int boardBatteryPercent = 0;
unsigned long lastBoardBatteryRead = 0;

#define CMD_SET_SIDE_COLOR 110

struct Message { uint8_t cmd, team, data; };

bool sidesSwapped = false;   // false: Left=Team1(Blue), Right=Team2(Red); true: swapped
uint8_t remoteMac[2][6] = {{0}, {0}};
bool remoteMacKnown[2] = {false, false};
static const uint8_t broadcastAddress[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

int leftTeam() { return sidesSwapped ? 1 : 0; }
int rightTeam() { return sidesSwapped ? 0 : 1; }
int sideForTeam(int team) { return sidesSwapped ? (1 - team) : team; }
int teamForRemoteSide(int remoteIdx) { return sidesSwapped ? (1 - remoteIdx) : remoteIdx; }

#define HISTORY_LEN 16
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
  bool sidesSwapped;
};
GameState history[HISTORY_LEN];
int historyCount = 0;

void pushHistory();
void undoPoint(int team);
void flashTeamColor(int team);
void scorePoint(int team);
void drawMainScreen();
void drawMatchOverScreen();
void handleGameWon(int team);
void resetAll();
void ensureRemotePeer(int remoteIdx, const uint8_t *mac);
void sendSideColorSync();
void drawSwapAnimation(int oldLeft, int oldRight);

// ================== FUNCTIONS ==================

void ensureRemotePeer(int remoteIdx, const uint8_t *mac) {
  if (remoteIdx < 0 || remoteIdx > 1 || !mac) return;
  if (remoteMacKnown[remoteIdx] && memcmp(remoteMac[remoteIdx], mac, 6) == 0) return;
  if (remoteMacKnown[remoteIdx]) {
    esp_now_del_peer(remoteMac[remoteIdx]);
  }
  memcpy(remoteMac[remoteIdx], mac, 6);
  remoteMacKnown[remoteIdx] = true;
  if (!esp_now_is_peer_exist(mac)) {
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0;
    peer.encrypt = false;
    esp_now_add_peer(&peer);
  }
}

void sendSideColorSync() {
  Message syncMsg = {CMD_SET_SIDE_COLOR, 0, (uint8_t)(sidesSwapped ? 1 : 0)};
  esp_now_send(broadcastAddress, (uint8_t *)&syncMsg, sizeof(syncMsg));
  for (int i = 0; i < 2; i++) {
    if (remoteMacKnown[i]) {
      esp_now_send(remoteMac[i], (uint8_t *)&syncMsg, sizeof(syncMsg));
    }
  }
  Serial.printf("Side color sync sent: swapped=%d (Left=%s, Right=%s)\n",
                sidesSwapped ? 1 : 0,
                leftTeam() == 0 ? "BLUE" : "RED",
                rightTeam() == 0 ? "BLUE" : "RED");
}

void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (!data || len < (int)sizeof(Message)) return;
  Message msg; memcpy(&msg, data, sizeof(msg));
  int r = msg.team - 1; if (r < 0 || r > 1) return;
  if (info && info->src_addr) ensureRemotePeer(r, info->src_addr);
  int t = teamForRemoteSide(r);
  Serial.printf("ESP-NOW cmd=%u side=%u (team=%d) data=%u\n", msg.cmd, msg.team, t + 1, msg.data);
  switch (msg.cmd) {
    case 0:
      scorePoint(t);
      return;
    case 1: {
      bool prevSwap = sidesSwapped;
      undoPoint(t);
      if (sidesSwapped != prevSwap) sendSideColorSync();
      break;
    }
    case 99:
      resetAll();
      if (deathMatchMode) { dmStartTime = millis(); dmSeconds = 0; }
      break;
    case 100:
      batteryPercent[r] = msg.data;
      lastBatteryTime[r] = millis();
      remoteSleep[r] = false;
      sendSideColorSync();
      break;
    case 101:
      remoteSleep[r] = true;
      break;
    case 102:
      deathMatchMode = !deathMatchMode;
      if (deathMatchMode) {
        dmStartTime = millis();
        dmSeconds = 0;
        resetAll();
      }
      break;
  }
  if (!blackout) {
    drawMainScreen();
    FastLED.show();
  }
}

int getBoardBatteryPercent() {
  int raw = analogRead(BATTERY_PIN);
  int percent = map(raw, 1600, 2130, 0, 100);
  return constrain(percent, 0, 100);
}

uint8_t reverseBits(uint8_t b, int bits) {
  uint8_t r = 0;
  for (int i = 0; i < bits; i++) { r = (r << 1) | (b & 1); b >>= 1; }
  return r;
}

int getLED(int x, int y) {
  if (MIRROR) y = MATRIX_HEIGHT - 1 - y;
  if (ZIGZAG && (y % 2 == 1)) x = MATRIX_WIDTH - 1 - x;
  return y * MATRIX_WIDTH + x;
}

void drawSmallChar(int x, int y, char ch, CRGB color) {
  const uint8_t* font;
  if (ch >= '0' && ch <= '9') font = smallFont[ch - '0'];
  else if (ch == 'A') font = smallA;
  else if (ch == 'D') font = smallD;
  else if (ch == 'S') font = smallS;
  else if (ch == 'P') font = smallP;
  else if (ch == '-') font = smallDash;
  else return;
  for (int row = 0; row < 5; row++) {
    uint8_t bits = font[row];
    if (REVERSE_FONT_BITS) bits = reverseBits(bits, 3);
    for (int col = 0; col < 3; col++) {
      if (bits & (1 << col)) leds[getLED(x + col, y + row)] = color;
    }
  }
}

void drawSmallText(int x, int y, const char* text, CRGB color) {
  int len = strlen(text);
  for (int i = 0; i < len; i++) drawSmallChar(x + i*4, y, text[i], color);
}

void drawSmallDigit(int x, int y, int digit, CRGB color) {
  drawSmallChar(x, y, '0' + digit, color);
}

void drawLargeDigit(int x, int y, int digit, CRGB color) {
  for (int row = 0; row < 9; row++) {
    uint8_t bits = largeDigits[digit][row];
    if (REVERSE_FONT_BITS) bits = reverseBits(bits, 5);
    for (int col = 0; col < 5; col++) {
      if (bits & (1 << col)) leds[getLED(x + col, y + row)] = color;
    }
  }
}

CRGB getRemoteBatteryColor(int perc, bool sleeping, long timeSince) {
  if (perc == -1 || timeSince > 300000) return orangeColor;
  if (sleeping) return yellowColor;
  return greenColor;
}

CRGB getBoardBatteryColor(int perc) {
  if (perc >= 60) return greenColor;
  if (perc >= 20) return yellowColor;
  return orangeColor;
}

void drawBatteryBarAt(int startX, int perc, CRGB barColor) {
  int bars = (perc >= 0) ? (perc / 20) + 1 : 0;
  bars = constrain(bars, 0, 5);
  int bottomY = MATRIX_HEIGHT - 1;
  for (int i = 0; i < 5; i++) {
    leds[getLED(startX + i, bottomY)] = (i < bars) ? barColor : blackColor;
  }
}

void drawAllBatteryBars() {
  int perc0 = batteryPercent[0];
  long timeSince0 = millis() - lastBatteryTime[0];
  drawBatteryBarAt(REMOTE_BATTERY_LEFT_X, perc0,
                   getRemoteBatteryColor(perc0, remoteSleep[0], timeSince0));

  drawBatteryBarAt(BOARD_BATTERY_X, boardBatteryPercent,
                   getBoardBatteryColor(boardBatteryPercent));

  int perc1 = batteryPercent[1];
  long timeSince1 = millis() - lastBatteryTime[1];
  drawBatteryBarAt(REMOTE_BATTERY_RIGHT_X, perc1,
                   getRemoteBatteryColor(perc1, remoteSleep[1], timeSince1));
}

void resetAll() {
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
  sidesSwapped = false;
  sendSideColorSync();
}

void captureState(GameState *s) {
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
  s->sidesSwapped = sidesSwapped;
}

void restoreState(const GameState *s) {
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
  sidesSwapped = s->sidesSwapped;
}

void pushHistory() {
  if (historyCount == HISTORY_LEN) {
    memmove(&history[0], &history[1], sizeof(GameState) * (HISTORY_LEN - 1));
    historyCount = HISTORY_LEN - 1;
  }
  captureState(&history[historyCount++]);
}

void undoPoint(int team) {
  (void)team;
  if (historyCount <= 0) return;
  restoreState(&history[--historyCount]);
  if (deathMatchMode) dmStartTime = millis() - (unsigned long)dmSeconds * 1000UL;
}

void flashTeamColor(int team) {
  CRGB c = (team == 0) ? team1Color : team2Color;
  fill_solid(leds, NUM_LEDS, c);
  FastLED.show();
  delay(20);
}

const char* getPointStr(int team) {
  if (inTiebreak) { static char buf[3]; sprintf(buf, "%02d", points[team]); return buf; }
  if (points[team] < 3) { const char* strs[] = {"00","15","30"}; return strs[points[team]]; }
  if (advantageTeam == -1 && deuceCount >= 2) return "SP";
  if (advantageTeam == team) return "AD";
  return "40";
}

CRGB brighten40(CRGB color) {
  return CRGB(
    min(255, color.r * 14 / 10),
    min(255, color.g * 14 / 10),
    min(255, color.b * 14 / 10)
  );
}

bool isBlackBackground() {
  return colorMode == COLOR_MODE_TEAMS_BLACK || colorMode == COLOR_MODE_WHITE_BLACK;
}

CRGB getFadedTeam1() {
  if (isBlackBackground()) return blackColor;
  return (colorMode == COLOR_MODE_TEAMS) ? fadedTeam1 : brighten40(fadedTeam1);
}

CRGB getFadedTeam2() {
  if (isBlackBackground()) return blackColor;
  return (colorMode == COLOR_MODE_TEAMS) ? fadedTeam2 : brighten40(fadedTeam2);
}

void drawFadedBackground() {
  CRGB fLeft  = (leftTeam() == 0)  ? getFadedTeam1() : getFadedTeam2();
  CRGB fRight = (rightTeam() == 0) ? getFadedTeam1() : getFadedTeam2();
  for (int x = 0; x < 8; x++)  for (int y = 0; y < 16; y++) leds[getLED(x,y)] = fLeft;
  for (int x = 8; x < 16; x++) for (int y = 0; y < 16; y++) leds[getLED(x,y)] = fRight;
}

void drawHorizontalFadedBackground(bool topIsTeam1) {
  CRGB f1 = getFadedTeam1();
  CRGB f2 = getFadedTeam2();
  CRGB top = topIsTeam1 ? f1 : f2;
  CRGB bottom = topIsTeam1 ? f2 : f1;
  for (int y = 0; y < 8; y++) for (int x = 0; x < 16; x++) leds[getLED(x,y)] = top;
  for (int y = 8; y < 16; y++) for (int x = 0; x < 16; x++) leds[getLED(x,y)] = bottom;
}

CRGB dimScoreColor(CRGB color) {
  return CRGB(color.r / 6, color.g / 6, color.b / 6);
}

CRGB getScoreColor(int team) {
  switch (colorMode) {
    case COLOR_MODE_TEAMS:
    case COLOR_MODE_TEAMS_BLACK: return (team == 0) ? team1Color : team2Color;
    case COLOR_MODE_YELLOW: return yellowColor;
    case COLOR_MODE_RED: return CRGB::Red;
    default: return whiteColor;  // COLOR_MODE_WHITE, COLOR_MODE_WHITE_BLACK
  }
}

CRGB getSetScoreColor(int team, int set) {
  bool played = (set <= currentSet);
  CRGB color = getScoreColor(team);
  if (played) return color;
  if (colorMode == COLOR_MODE_WHITE || colorMode == COLOR_MODE_WHITE_BLACK) return dimWhite;
  if (colorMode == COLOR_MODE_TEAMS || colorMode == COLOR_MODE_TEAMS_BLACK) return (team == 0) ? dimTeam1 : dimTeam2;
  return dimScoreColor(color);
}

void advanceServe() {
  servePlayer[serveTeam] ^= 1;
  serveTeam ^= 1;
}

// Tie-break: the player due this game serves the first point only.
// After that, service blocks are two points, same player order as the set.
void currentServer(int *teamOut, int *playerOut) {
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

void drawServeDots() {
  if (!serveChosen) return;
  int team, player;
  currentServer(&team, &player);
  int x = (sideForTeam(team) == 0) ? 0 : MATRIX_WIDTH - 1;
  int y = (player == 0) ? 0 : 8;
  leds[getLED(x, y)] = yellowColor;
  leds[getLED(x, y + 1)] = yellowColor;
}

bool matchIsBlank() {
  if (deathMatchMode || inTiebreak || matchOver || currentSet) return false;
  if (points[0] || points[1] || deuceCount || advantageTeam != -1) return false;
  if (sets[0] || sets[1]) return false;
  for (int set = 0; set < 3; set++) {
    if (games[0][set] || games[1][set]) return false;
  }
  return true;
}

void drawMainScreen() {
  if (matchOver) { drawMatchOverScreen(); return; }
  if (deathMatchMode) {
    drawHorizontalFadedBackground(true);
    int m = dmSeconds / 60;
    int s = dmSeconds % 60;
    if (m > 99) m = 99;
    if (m >= 10) {
      // MM:SS needs 12 digit columns + colon; minutes x0-6, gap x7,
      // colon x8, seconds x9-15 (was 4-6 under the x6 colon).
      drawSmallDigit(0, 2, m / 10, deathTeam1Color);
      drawSmallDigit(4, 2, m % 10, deathTeam1Color);
      leds[getLED(8, 3)] = whiteColor; leds[getLED(8, 4)] = whiteColor;
      drawSmallDigit(9, 2, s/10, deathTeam2Color);
      drawSmallDigit(13, 2, s%10, deathTeam2Color);
    } else {
      drawSmallDigit(2, 2, m, deathTeam1Color);
      leds[getLED(6, 3)] = whiteColor; leds[getLED(6, 4)] = whiteColor;
      drawSmallDigit(8, 2, s/10, deathTeam2Color);
      drawSmallDigit(12, 2, s%10, deathTeam2Color);
    }
    char buf1[3]; sprintf(buf1, "%02d", points[0]);
    char buf2[3]; sprintf(buf2, "%02d", points[1]);
    drawSmallText(0, 10, buf1, deathTeam1Color);
    drawSmallText(9, 10, buf2, deathTeam2Color);
  } else {
    int lt = leftTeam();
    int rt = rightTeam();
    drawFadedBackground();
    drawLargeDigit(1, 0, games[lt][currentSet], getScoreColor(lt));
    drawLargeDigit(10, 0, games[rt][currentSet], getScoreColor(rt));
    drawSmallText(0, 10, getPointStr(lt), getScoreColor(lt));
    drawSmallText(9, 10, getPointStr(rt), getScoreColor(rt));
    drawServeDots();
  }
  drawAllBatteryBars();
}

void drawSetScores(bool team1OnTop) {
  int offsetY = 3;
  int startX = 2;
  for (int set = 0; set < 3; set++) {
    CRGB c1 = getSetScoreColor(0, set);
    CRGB c2 = getSetScoreColor(1, set);
    if (team1OnTop) {
      drawSmallDigit(startX + set * 4, offsetY, games[0][set], c1);
      drawSmallDigit(startX + set * 4, offsetY + 6, games[1][set], c2);
    } else {
      drawSmallDigit(startX + set * 4, offsetY, games[1][set], c2);
      drawSmallDigit(startX + set * 4, offsetY + 6, games[0][set], c1);
    }
  }
}

void drawSecondaryScreen() {
  bool team1Leads = (sets[0] >= sets[1]);
  drawHorizontalFadedBackground(team1Leads);
  drawSetScores(team1Leads);
  for (int x = 0; x < 16; x++) { leds[getLED(x,0)] = greenColor; leds[getLED(x,15)] = greenColor; }
  for (int y = 0; y < 16; y++) { leds[getLED(0,y)] = greenColor; leds[getLED(15,y)] = greenColor; }
  drawServeDots();
}

void drawMatchOverScreen() {
  bool winnerIsTeam1 = (winner == 0);
  drawHorizontalFadedBackground(winnerIsTeam1);
  drawSetScores(winnerIsTeam1);
  CRGB winCol = winnerIsTeam1 ? team1Color : team2Color;
  for (int cycle = 0; cycle < 5; cycle++) {
    for (int offset = 0; offset < 8; offset++) {
      for (int x = 0; x < 16; x++) { leds[getLED(x,0)] = blackColor; leds[getLED(x,15)] = blackColor; }
      for (int y = 0; y < 16; y++) { leds[getLED(0,y)] = blackColor; leds[getLED(15,y)] = blackColor; }
      for (int x = 0; x < 16; x++) {
        CRGB c = ((x + offset) % 2 == 0) ? winCol : whiteColor;
        leds[getLED(x,0)] = c;
        leds[getLED(x,15)] = c;
      }
      for (int y = 1; y < 15; y++) {
        CRGB c = ((y + offset) % 2 == 0) ? winCol : whiteColor;
        leds[getLED(0,y)] = c;
        leds[getLED(15,y)] = c;
      }
      FastLED.show();
      delay(75);
    }
  }
}

void addPixelClipped(int x, int y, CRGB color) {
  if (x < 0 || x >= MATRIX_WIDTH || y < 0 || y >= MATRIX_HEIGHT - 1) return;
  leds[getLED(x, y)] += color;
}

void drawLargeDigitAdditiveClipped(int x, int y, int digit, CRGB color) {
  if (digit < 0 || digit > 9) return;
  for (int row = 0; row < 9; row++) {
    uint8_t bits = largeDigits[digit][row];
    if (REVERSE_FONT_BITS) bits = reverseBits(bits, 5);
    for (int col = 0; col < 5; col++) {
      if (bits & (1 << col)) addPixelClipped(x + col, y + row, color);
    }
  }
}

void drawSmallCharAdditiveClipped(int x, int y, char ch, CRGB color) {
  const uint8_t* font;
  if (ch >= '0' && ch <= '9') font = smallFont[ch - '0'];
  else if (ch == 'A') font = smallA;
  else if (ch == 'D') font = smallD;
  else if (ch == 'S') font = smallS;
  else if (ch == 'P') font = smallP;
  else if (ch == '-') font = smallDash;
  else return;
  for (int row = 0; row < 5; row++) {
    uint8_t bits = font[row];
    if (REVERSE_FONT_BITS) bits = reverseBits(bits, 3);
    for (int col = 0; col < 3; col++) {
      if (bits & (1 << col)) addPixelClipped(x + col, y + row, color);
    }
  }
}

void drawSmallTextAdditiveClipped(int x, int y, const char* text, CRGB color) {
  int len = strlen(text);
  for (int i = 0; i < len; i++) drawSmallCharAdditiveClipped(x + i * 4, y, text[i], color);
}

// Smoothly slide both teams' scores from their old sides to their new swapped sides
void drawSwapAnimation(int oldLeft, int oldRight) {
  char leftPts[4];
  char rightPts[4];
  strncpy(leftPts, getPointStr(oldLeft), sizeof(leftPts) - 1);
  leftPts[sizeof(leftPts) - 1] = '\0';
  strncpy(rightPts, getPointStr(oldRight), sizeof(rightPts) - 1);
  rightPts[sizeof(rightPts) - 1] = '\0';

  int leftGames = games[oldLeft][currentSet];
  int rightGames = games[oldRight][currentSet];
  CRGB leftCol = getScoreColor(oldLeft);
  CRGB rightCol = getScoreColor(oldRight);
  CRGB fOldLeft = (oldLeft == 0) ? getFadedTeam1() : getFadedTeam2();
  CRGB fOldRight = (oldRight == 0) ? getFadedTeam1() : getFadedTeam2();

  // Left digits are at x=1 (large) / x=0 (small); Right at x=10 / x=9 -> exact 9 px travel
  for (int step = 0; step <= 9; step++) {
    // Transition background smoothly from old side layout to new side layout
    uint8_t blendAmt = (uint8_t)((step * 255) / 9);
    CRGB bgLeft = blend(fOldLeft, fOldRight, blendAmt);
    CRGB bgRight = blend(fOldRight, fOldLeft, blendAmt);
    for (int y = 0; y < MATRIX_HEIGHT - 1; y++) {
      for (int x = 0; x < 8; x++)  leds[getLED(x, y)] = bgLeft;
      for (int x = 8; x < 16; x++) leds[getLED(x, y)] = bgRight;
    }

    drawLargeDigitAdditiveClipped(1 + step, 0, leftGames, leftCol);
    drawSmallTextAdditiveClipped(0 + step, 10, leftPts, leftCol);

    drawLargeDigitAdditiveClipped(10 - step, 0, rightGames, rightCol);
    drawSmallTextAdditiveClipped(9 - step, 10, rightPts, rightCol);

    drawAllBatteryBars();
    FastLED.show();

    if (step == 0) delay(400);
    else if (step == 9) delay(350);
    else delay(110);
  }
}

void handleGameWon(int team) {
  if (deathMatchMode) return;
  points[0] = points[1] = 0;
  deuceCount = 0;
  advantageTeam = -1;
  games[team][currentSet]++;
  int total = games[0][currentSet] + games[1][currentSet];
  bool needSwap = (total % 2 == 1);
  if (inTiebreak) {
    if (games[team][currentSet] >= 7 && games[team][currentSet] - games[1-team][currentSet] >= 2) {
      inTiebreak = false;
      sets[team]++;
      if (sets[team] >= 2) { matchOver = true; winner = team; }
      else currentSet++;
    }
  } else {
    if (games[team][currentSet] >= 6 && games[team][currentSet] - games[1-team][currentSet] >= 2) {
      sets[team]++;
      if (sets[team] >= 2) { matchOver = true; winner = team; }
      else currentSet++;
    } else if (games[0][currentSet] == 6 && games[1][currentSet] == 6) {
      inTiebreak = true;
    }
  }
  advanceServe();
  int oldLeft = leftTeam();
  int oldRight = rightTeam();
  if (needSwap && !matchOver) {
    sidesSwapped = !sidesSwapped;
    sendSideColorSync();
  }
  if (blackout) return;
  if (matchOver) {
    drawMatchOverScreen();
    FastLED.show();
  } else {
    drawSecondaryScreen();
    FastLED.show();
    delay(5000);
    if (needSwap) drawSwapAnimation(oldLeft, oldRight);
    drawMainScreen();
    FastLED.show();
  }
}

void scorePoint(int team) {
  if (matchOver) return;
  // At 0-0 the first score press picks that side's player 1. It is not a point.
  if (!serveChosen && matchIsBlank()) {
    pushHistory();
    serveTeam = team;
    servePlayer[0] = 0;
    servePlayer[1] = 0;
    serveChosen = true;
    Serial.printf("Serve started: team %d player 1\n", team + 1);
    if (!blackout) {
      drawMainScreen();
      FastLED.show();
    }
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
  if (!blackout) flashTeamColor(team);
  if (wonGame) {
    handleGameWon(team);
  } else {
    bool tbSwap = (!deathMatchMode && inTiebreak && ((points[0] + points[1]) % 6 == 0));
    int oldLeft = leftTeam();
    int oldRight = rightTeam();
    if (tbSwap) {
      sidesSwapped = !sidesSwapped;
      sendSideColorSync();
    }
    if (!blackout) {
      if (tbSwap) drawSwapAnimation(oldLeft, oldRight);
      drawMainScreen();
      FastLED.show();
    }
  }
}

void rainbowAnimation() {
  for (int hue = 0; hue < 256; hue += 4) {
    fill_rainbow(leds, NUM_LEDS, hue, 8);
    FastLED.show();
    delay(20);
  }
  fill_solid(leds, NUM_LEDS, blackColor);
  FastLED.show();
}

void drawAbacus(int leftBeads[4], int rightBeads[4]) {
  for (int yy = 12; yy < 16; yy++) for (int xx = 0; xx < 16; xx++) leds[getLED(xx, yy)] = CRGB::Black;
  for (int r = 0; r < 4; r++) {
    int yy = 12 + r;
    for (int b = 0; b < leftBeads[r]; b++)  leds[getLED(b, yy)] = CRGB::Red;
    for (int b = 0; b < rightBeads[r]; b++) leds[getLED(15 - b, yy)] = CRGB::Blue;
  }
}

void padelPixelPanelAndAnimation() {
  fill_solid(leds, NUM_LEDS, CRGB::Black);
  FastLED.show();

  for (int y = 0; y < 11; y++) {
    if (y < 5) {
      int row = y;
      for (int let = 0; let < 5; let++) {
        CRGB letterColor = colors[let % 7];
        for (int col = 0; col < 3; col++) {
          if (lettersTopPadel[let][row][col]) {
            int x = let * 3 + col;
            leds[getLED(x, y)] = letterColor;
          }
        }
      }
    }
    if (y >= 6 && y < 11) {
      int row = y - 6;
      for (int let = 0; let < 5; let++) {
        CRGB letterColor = colors[let % 7];
        for (int col = 0; col < 3; col++) {
          if (lettersBottomPixel[let][row][col]) {
            int x = let * 3 + col;
            leds[getLED(x, y)] = letterColor;
          }
        }
      }
    }
    FastLED.show();
    delay(500);
  }

  int leftBeads[4] = {5,5,0,0};
  int rightBeads[4] = {0,0,5,5};
  drawAbacus(leftBeads, rightBeads);
  FastLED.show();
  delay(1000);

  int totalMoves = 10;
  while (totalMoves > 0) {
    int simMoves = min((int)random(1,6), totalMoves);
    totalMoves -= simMoves;
    int selectedRods[5];
    for (int i = 0; i < simMoves; i++) {
      int r; do { r = random(4); } while (leftBeads[r] + rightBeads[r] == 0);
      selectedRods[i] = r;
    }
    int startX[5], endX[5], stepDir[5];
    bool fromLeft[5];
    for (int i = 0; i < simMoves; i++) {
      int r = selectedRods[i];
      fromLeft[i] = (leftBeads[r] > 0 && random(2));
      if (!fromLeft[i] && rightBeads[r] == 0) fromLeft[i] = true;
      if (fromLeft[i]) {
        startX[i] = leftBeads[r] - 1; leftBeads[r]--;
        endX[i] = 15 - rightBeads[r]; stepDir[i] = 1;
      } else {
        startX[i] = 15 - (rightBeads[r] - 1); rightBeads[r]--;
        endX[i] = leftBeads[r]; stepDir[i] = -1;
      }
    }
    int maxDist = 0;
    for (int i = 0; i < simMoves; i++) maxDist = max(maxDist, abs(endX[i] - startX[i]));
    for (int f = 1; f <= maxDist; f++) {
      drawAbacus(leftBeads, rightBeads);
      for (int i = 0; i < simMoves; i++) {
        if (f > abs(endX[i] - startX[i])) continue;
        int curX = startX[i] + f * stepDir[i];
        int yy = 12 + selectedRods[i];
        CRGB moveColor = (curX < 8) ? CRGB::Red : CRGB::Blue;
        leds[getLED(curX, yy)] = moveColor;
      }
      FastLED.show();
      delay(100);
    }
    for (int i = 0; i < simMoves; i++) {
      int r = selectedRods[i];
      if (fromLeft[i]) rightBeads[r]++; else leftBeads[r]++;
    }
    drawAbacus(leftBeads, rightBeads);
    FastLED.show();
    delay(300);
  }
  delay(5000);
  fill_solid(leds, NUM_LEDS, CRGB::Black);
  FastLED.show();
  delay(1000);
}

void hopBlackoutPixel() {
  int nx = random(MATRIX_WIDTH);
  int ny = random(MATRIX_HEIGHT);
  if (nx == blackoutX && ny == blackoutY) {
    nx = (nx + 1 + random(MATRIX_WIDTH - 1)) % MATRIX_WIDTH;
  }
  blackoutX = nx;
  blackoutY = ny;
  blackoutGreen = !blackoutGreen;
  fill_solid(leds, NUM_LEDS, CRGB::Black);
  leds[getLED(blackoutX, blackoutY)] = blackoutGreen ? CRGB::Green : CRGB::Yellow;
  FastLED.show();
  lastBlackoutHop = millis();
}

void handleButton() {
  static bool buttonPressed = false;
  static unsigned long pressStart = 0;
  bool pressed = (digitalRead(BUTTON_PIN) == LOW);

  if (pressed && !buttonPressed) {
    buttonPressed = true;
    pressStart = millis();
  }

  if (!pressed && buttonPressed) {
    unsigned long duration = millis() - pressStart;
    buttonPressed = false;

    if (duration >= BLACKOUT_HOLD_MS) {
      blackout = !blackout;
      Serial.println(blackout ? "Blackout on" : "Blackout off");
      if (blackout) hopBlackoutPixel();
      else {
        drawMainScreen();
        FastLED.show();
      }
    } else if (duration >= DEATHMATCH_HOLD_MS) {
      deathMatchMode = !deathMatchMode;
      if (deathMatchMode) {
        dmStartTime = millis();
        dmSeconds = 0;
        resetAll();
      }
      if (!blackout) {
        drawMainScreen();
        FastLED.show();
      }
    } else if (duration > 50 && !blackout) {
      colorMode = (colorMode + 1) % NUM_COLOR_MODES;
      drawMainScreen();
      FastLED.show();
    }
  }
}

void printNetworkAddress() {
  Serial.println();
  Serial.println("=== Padel Scoreboard v1.1 ===");
  uint8_t mac[6];
  WiFi.macAddress(mac);
  Serial.printf("MAC: %02X:%02X:%02X:%02X:%02X:%02X\n",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  Serial.printf("uint8_t scoreboardAddress[] = {0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X, 0x%02X};\n",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  Serial.printf("WiFi channel: %d\n", WiFi.channel());
  Serial.println("Paste the array into the remote sketch to hardcode this master.");
}

void setup() {
  Serial.begin(115200);
  unsigned long serialWait = millis();
  while (!Serial && millis() - serialWait < 3000) delay(10);
  delay(100);

  pinMode(DRIVER_EN_PIN, OUTPUT);
  digitalWrite(DRIVER_EN_PIN, HIGH);

  FastLED.addLeds<WS2812B, LED_PIN, GRB>(leds, NUM_LEDS);
  FastLED.setBrightness(BRIGHTNESS);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  boardBatteryPercent = getBoardBatteryPercent();
  lastBoardBatteryRead = millis();

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  randomSeed(esp_random());
  printNetworkAddress();

  rainbowAnimation();
  padelPixelPanelAndAnimation();

  esp_now_init();
  esp_now_register_recv_cb(onReceive);
  {
    esp_now_peer_info_t bcast = {};
    memcpy(bcast.peer_addr, broadcastAddress, 6);
    bcast.channel = 0;
    bcast.encrypt = false;
    esp_now_add_peer(&bcast);
  }
  resetAll();
  drawMainScreen();
  FastLED.show();
  printNetworkAddress();
}

void loop() {
  static bool macPrinted = false;
  if (!macPrinted && Serial) {
    printNetworkAddress();
    macPrinted = true;
  }

  handleButton();

  if (millis() - lastBoardBatteryRead > BATTERY_READ_INTERVAL) {
    boardBatteryPercent = getBoardBatteryPercent();
    lastBoardBatteryRead = millis();
    if (!matchOver && !blackout) {
      drawMainScreen();
      FastLED.show();
    }
  }

  if (deathMatchMode) {
    unsigned long elapsed = (millis() - dmStartTime) / 1000;
    int elapsedSec = (elapsed > DM_MAX_SECONDS) ? DM_MAX_SECONDS : (int)elapsed;
    if (elapsedSec != dmSeconds) {
      dmSeconds = elapsedSec;
      if (!blackout) {
        drawMainScreen();
        FastLED.show();
      }
    }
  }

  if (blackout && millis() - lastBlackoutHop >= BLACKOUT_HOP_MS) {
    hopBlackoutPixel();
  }
  delay(100);
}