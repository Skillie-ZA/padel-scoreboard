// ===============================================
// Padel Scoreboard v1.3 - ESP32-C3 16x16
// Same firmware as the ESP32-C6 16x16 board.
// GPIO 6 = WS2812 matrix | GPIO 5 = mode button
// GPIO 0 = battery ADC (same as the C6 board)
// Board button: <1s = cycle score colors | 1-3s = deathmatch | 3s+ = blackout
// Serve: two yellow dots on the outer column of the serving side.
//   Player 1 is the top two pixels. Player 2 is the pair between the game and the points.
//   At 0-0 the first score press only starts that side's player 1. It does not add a point.
//   Service then changes each game. In a tie-break the due server serves one point,
//   then each player serves two in the same order.
// Blackout keeps ESP-NOW up. One yellow/green pixel hops; the rest of the matrix is off.
// No deep sleep or Wi-Fi power save.
// Color modes: 0 white | 1 teams | 2 yellow | 3 red (on blue/red) | 4 teams | 5 white (on black)
// ESP-NOW: 0 score, 1 undo, 99 reset, 100 battery, 101 sleep, 102 deathmatch
// Wi-Fi STA MAC is this chip's own address, printed on Serial at boot.
// Remotes stay paired to whichever board they were hardcoded for.
// ===============================================

#include <FastLED.h>
#include <WiFi.h>
#include <esp_now.h>

#define LED_PIN 6
#define BUTTON_PIN 5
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
// 0 white on blue|red, 1 blue|red on blue|red, 2 yellow on blue|red,
// 3 red on blue|red, 4 blue|red on black, 5 white on black
#define COLOR_MODE_WHITE 1
#define COLOR_MODE_TEAMS 2
#define COLOR_MODE_YELLOW 3
#define COLOR_MODE_RED 4
#define COLOR_MODE_TEAMS_BLACK 0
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

struct Message { uint8_t cmd, team, data; };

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

// ================== FUNCTIONS ==================

void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  Message msg; memcpy(&msg, data, sizeof(msg));
  int t = msg.team-1; if(t<0||t>1) return;
  Serial.printf("ESP-NOW cmd=%u team=%u data=%u\n", msg.cmd, msg.team, msg.data);
  switch(msg.cmd){
    case 0:
      scorePoint(t);
      return;
    case 1:
      undoPoint(t);
      break;
    case 99:
      resetAll();
      if (deathMatchMode) { dmStartTime = millis(); dmSeconds = 0; }
      break;
    case 100: batteryPercent[t]=msg.data; lastBatteryTime[t]=millis(); remoteSleep[t]=false; break;
    case 101: remoteSleep[t]=true; break;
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
  CRGB f1 = getFadedTeam1();
  CRGB f2 = getFadedTeam2();
  for (int x = 0; x < 8; x++) for (int y = 0; y < 16; y++) leds[getLED(x,y)] = f1;
  for (int x = 8; x < 16; x++) for (int y = 0; y < 16; y++) leds[getLED(x,y)] = f2;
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
  int x = (team == 0) ? 0 : MATRIX_WIDTH - 1;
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
    drawFadedBackground();
    drawLargeDigit(1, 0, games[0][currentSet], getScoreColor(0));
    drawLargeDigit(10, 0, games[1][currentSet], getScoreColor(1));
    drawSmallText(0, 10, getPointStr(0), getScoreColor(0));
    drawSmallText(9, 10, getPointStr(1), getScoreColor(1));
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

void drawSwapAnimation() {
  for (int i = 0; i < 3; i++) {
    for (int hue = 0; hue < 256; hue += 4) {
      fill_rainbow(leds, NUM_LEDS, hue, 8);
      FastLED.show();
      delay(20);
    }
  }
  fill_solid(leds, NUM_LEDS, blackColor);
  FastLED.show();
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
  if (blackout) return;
  if (matchOver) {
    drawMatchOverScreen();
    FastLED.show();
  } else {
    drawSecondaryScreen();
    FastLED.show();
    delay(5000);
    if (needSwap) drawSwapAnimation();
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
  if (wonGame) handleGameWon(team);
  else if (!blackout) {
    drawMainScreen();
    FastLED.show();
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

// v1.3: every lit Padel Pixel logo pixel gets its own random bright colour.
#define PADEL_PIXEL_SPARKLE_MS 125

static CRGB randomBrightColor() {
  return CHSV(random8(), 255, 255);
}

// Recolour the logo rows revealed so far (rows 0..revealedRows-1, gap row 5 stays dark).
void colorPadelPixelLogo(int revealedRows) {
  for (int y = 0; y < revealedRows && y < 11; y++) {
    const uint8_t (**letters)[3] = nullptr;
    int row = 0;
    if (y < 5) { letters = lettersTopPadel; row = y; }
    else if (y >= 6) { letters = lettersBottomPixel; row = y - 6; }
    else continue;
    for (int let = 0; let < 5; let++) {
      for (int col = 0; col < 3; col++) {
        if (letters[let][row][col]) {
          leds[getLED(let * 3 + col, y)] = randomBrightColor();
        }
      }
    }
  }
}

// Wait ms, re-randomising the revealed logo pixels every PADEL_PIXEL_SPARKLE_MS.
// Keeps the original total wait, so the splash duration is unchanged.
void sparkleWait(unsigned long ms, int revealedRows) {
  unsigned long start = millis();
  while (millis() - start < ms) {
    unsigned long left = ms - (millis() - start);
    delay(left < PADEL_PIXEL_SPARKLE_MS ? left : PADEL_PIXEL_SPARKLE_MS);
    if (millis() - start < ms) {
      colorPadelPixelLogo(revealedRows);
      FastLED.show();
    }
  }
}

void padelPixelPanelAndAnimation() {
  fill_solid(leds, NUM_LEDS, CRGB::Black);
  FastLED.show();

  for (int y = 0; y < 11; y++) {
    colorPadelPixelLogo(y + 1);
    FastLED.show();
    sparkleWait(500, y + 1);
  }

  int leftBeads[4] = {5,5,0,0};
  int rightBeads[4] = {0,0,5,5};
  drawAbacus(leftBeads, rightBeads);
  FastLED.show();
  sparkleWait(1000, 11);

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
  sparkleWait(5000, 11);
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
  Serial.println("=== Padel Scoreboard v1.3 ===");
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

  FastLED.addLeds<WS2812B, LED_PIN, GRB>(leds, NUM_LEDS);
  FastLED.setBrightness(BRIGHTNESS);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  boardBatteryPercent = getBoardBatteryPercent();
  lastBoardBatteryRead = millis();

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  randomSeed(esp_random());
  random16_set_seed(esp_random());  // FastLED RNG, different colours every boot
  printNetworkAddress();

  rainbowAnimation();
  padelPixelPanelAndAnimation();

  esp_now_init();
  esp_now_register_recv_cb(onReceive);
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