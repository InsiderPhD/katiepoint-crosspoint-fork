#include "Gray16Lab.h"

#if CROSSPOINT_GRAY16_LAB

#include <Arduino.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <Logging.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>

#include <algorithm>
#include <cstring>

#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/RenderLock.h"

namespace gray16lab {
namespace {

constexpr uint16_t W = 800, H = 480;
constexpr size_t LEVEL_BYTES = static_cast<size_t>(W / 2) * H;  // 4 bpp
constexpr size_t PLANE_BYTES = static_cast<size_t>(W / 8) * H;  // 1 bpp
constexpr unsigned long IDLE_MS = 30UL * 60 * 1000;

// The GRAY16TEST patch grid (src/main.cpp): 4x4 patches and four corner markers.
constexpr int GRID_X0 = 70, GRID_Y0 = 55, PATCH_W = 150, PATCH_H = 85, GAP_X = 20, GAP_Y = 10;
constexpr int FID_X = 17, FID_Y = 10, FID_SIZE = 36;

constexpr int MAX_FRAMES = 6;
constexpr int TABLES = 5, TABLE_LEN = 42;

struct Frame {
  uint8_t tables[TABLES * TABLE_LEN];
  uint8_t registers[24];
  uint8_t registersLen;
  uint8_t codes[64];  // 2 bits per (shown level * 16 + next level), first pair in the high bits
  bool hold;
};

// Everything the bench holds, in one PSRAM block for the length of the session:
// about 960 KB, far beyond the stack or internal RAM.
struct Lab {
  uint8_t shown[LEVEL_BYTES];
  uint8_t next[LEVEL_BYTES];
  // Every frame's planes, built before the first one runs, as a reader has them: the gaps between the
  // passes change the tones.
  uint8_t red[MAX_FRAMES][PLANE_BYTES];
  uint8_t bw[MAX_FRAMES][PLANE_BYTES];
  Frame frames[MAX_FRAMES];
  int count;
};

int hexDigit(const char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Decode `text` into `out`; the byte count, or -1 on a bad digit, an odd length or no room.
int parseHex(const char* text, uint8_t* out, const int room) {
  int n = 0;
  while (*text) {
    const int hi = hexDigit(text[0]);
    const int lo = hi < 0 ? -1 : hexDigit(text[1]);
    if (lo < 0 || n >= room) return -1;
    out[n++] = static_cast<uint8_t>(hi << 4 | lo);
    text += 2;
  }
  return n;
}

// Patch index 0..15, -1 for the page, 16 for a corner marker.
int patchAt(const int x, const int y) {
  const bool fx = (x >= FID_X && x < FID_X + FID_SIZE) || (x >= W - FID_X - FID_SIZE && x < W - FID_X);
  const bool fy = (y >= FID_Y && y < FID_Y + FID_SIZE) || (y >= H - FID_Y - FID_SIZE && y < H - FID_Y);
  if (fx && fy) return 16;
  const int gx = x - GRID_X0, gy = y - GRID_Y0;
  if (gx < 0 || gy < 0) return -1;
  const int col = gx / (PATCH_W + GAP_X), row = gy / (PATCH_H + GAP_Y);
  if (col >= 4 || row >= 4) return -1;
  if (gx - col * (PATCH_W + GAP_X) >= PATCH_W || gy - row * (PATCH_H + GAP_Y) >= PATCH_H) return -1;
  return row * 4 + col;
}

void fillCells(uint8_t* levels, const uint8_t cells[16], const uint8_t page, const uint8_t marker) {
  const auto at = [&](const int x, const int y) -> uint8_t {
    const int p = patchAt(x, y);
    return p < 0 ? page : p == 16 ? marker : cells[p];
  };
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; x += 2) levels[y * (W / 2) + x / 2] = static_cast<uint8_t>(at(x, y) << 4 | at(x + 1, y));
}

void buildPlanes(Lab& lab, const int f) {
  uint8_t code[256];
  for (int i = 0; i < 256; ++i) code[i] = lab.frames[f].codes[i >> 2] >> (6 - 2 * (i & 3)) & 3;
  const uint8_t* shown = lab.shown;
  const uint8_t* next = lab.next;
  for (size_t byte = 0; byte < PLANE_BYTES; ++byte) {
    uint8_t red = 0, bw = 0;
    for (int i = 0; i < 4; ++i, ++shown, ++next) {
      const uint8_t left = code[(*shown & 0xF0) | *next >> 4];
      const uint8_t right = code[(*shown & 0x0F) << 4 | (*next & 0x0F)];
      red = static_cast<uint8_t>(red << 2 | (left & 2) | right >> 1);
      bw = static_cast<uint8_t>(bw << 2 | (left & 1) << 1 | (right & 1));
    }
    lab.red[f][byte] = red;
    lab.bw[f][byte] = bw;
  }
}

// The 1-bpp frame that is black (0) where the pixel's level has its bit in `black`.
void baseFrame(const uint8_t* levels, const uint16_t black, uint8_t* fb) {
  for (size_t i = 0; i < PLANE_BYTES; ++i) {
    uint8_t bits = 0;
    for (int p = 0; p < 4; ++p, ++levels)
      bits = static_cast<uint8_t>(bits << 2 | (black >> (*levels >> 4) & 1) << 1 | (black >> (*levels & 0x0F) & 1));
    fb[i] = static_cast<uint8_t>(~bits);
  }
}

// One command line. The reply text, or nullptr after replying itself.
const char* handle(Lab& lab, char* line) {
  char* save = nullptr;
  const char* verb = strtok_r(line, " ", &save);
  const char* a = strtok_r(nullptr, " ", &save);
  const char* b = strtok_r(nullptr, " ", &save);
  const char* c = strtok_r(nullptr, " ", &save);
  if (!verb) return "ERR empty";
  const int f = a ? atoi(a) : -1;
  const bool frameOk = f >= 0 && f < MAX_FRAMES;

  if (!strcmp(verb, "PING")) return "OK";
  if (!strcmp(verb, "ROW")) {  // ROW frame table hex: zero-padded to 42 bytes
    const int t = b ? atoi(b) : -1;
    uint8_t row[TABLE_LEN] = {};
    if (!frameOk || t < 0 || t >= TABLES || !c || parseHex(c, row, TABLE_LEN) < 0) return "ERR row";
    memcpy(lab.frames[f].tables + t * TABLE_LEN, row, TABLE_LEN);
    return "OK";
  }
  if (!strcmp(verb, "REG")) {  // REG frame [hex]: records of command, length, bytes
    uint8_t registers[sizeof(Frame::registers)] = {};
    const int n = b ? parseHex(b, registers, sizeof(registers)) : 0;
    if (!frameOk || n < 0) return "ERR reg";
    int end = 0;
    while (end + 1 < n) end += 2 + registers[end + 1];
    if (end != n) return "ERR reg record";  // a short record would read past the buffer
    memcpy(lab.frames[f].registers, registers, sizeof(registers));
    lab.frames[f].registersLen = static_cast<uint8_t>(n);
    return "OK";
  }
  if (!strcmp(verb, "MAP")) {  // MAP frame hex(64 bytes)
    uint8_t codes[64] = {};
    if (!frameOk || !b || parseHex(b, codes, sizeof(codes)) != sizeof(codes)) return "ERR map";
    memcpy(lab.frames[f].codes, codes, sizeof(codes));
    return "OK";
  }
  if (!strcmp(verb, "HOLD")) {  // HOLD frame 0|1
    if (!frameOk || !b) return "ERR hold";
    lab.frames[f].hold = atoi(b) != 0;
    return "OK";
  }
  if (!strcmp(verb, "COUNT")) {
    if (f < 1 || f > MAX_FRAMES) return "ERR count";
    lab.count = f;
    return "OK";
  }
  if (!strcmp(verb, "CELLS")) {  // CELLS 16 levels, page level, marker level: 18 hex digits
    uint8_t v[18];
    if (!a || strlen(a) != sizeof(v)) return "ERR cells";
    for (size_t i = 0; i < sizeof(v); ++i) {
      const int d = hexDigit(a[i]);
      if (d < 0) return "ERR cells";
      v[i] = static_cast<uint8_t>(d);
    }
    fillCells(lab.next, v, v[16], v[17]);
    return "OK";
  }
  if (!strcmp(verb, "DITHER")) {  // patch i: i/15 of its area black, in 4x4-pixel dots; the camera's tone reference
    static constexpr uint8_t bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    for (int y = 0; y < H; ++y) {
      for (int x = 0; x < W; ++x) {
        const int p = patchAt(x, y);
        const int threshold = bayer[(y / 4 % 4) * 4 + x / 4 % 4];
        const bool black = p == 16 || (p >= 0 && p * 16 / 15 > threshold);
        uint8_t& pair = lab.next[y * (W / 2) + x / 2];
        const uint8_t level = black ? 15 : 0;
        pair = (x & 1) ? static_cast<uint8_t>((pair & 0xF0) | level) : static_cast<uint8_t>((pair & 0x0F) | level << 4);
      }
    }
    return "OK";
  }
  if (!strcmp(verb, "RAW")) {  // then 192000 bytes: the next page, 4 bpp, high nibble = left pixel
    logSerial.printf("G16LAB SEND\n");
    logSerial.flush();
    size_t got = 0;
    for (unsigned long last = millis(); got < LEVEL_BYTES && millis() - last < 3000;) {
      const int waiting = logSerial.available();
      if (waiting <= 0) {
        delay(1);
        continue;
      }
      got += logSerial.readBytes(lab.next + got, std::min(static_cast<size_t>(waiting), LEVEL_BYTES - got));
      last = millis();
      esp_task_wdt_reset();
    }
    return got == LEVEL_BYTES ? "OK" : "ERR raw";
  }
  if (!strcmp(verb, "LIGHT")) {  // LIGHT brightness(0..100), until the next light change after EXIT
    if (f < 0 || f > 100) return "ERR light";
    halFrontlight.apply(static_cast<uint8_t>(f), 0);
    return "OK";
  }
  if (!strcmp(verb, "BASE")) {  // BASE 0|1: a full refresh to all white (0) or all black (1)
    if (f != 0 && f != 1) return "ERR base";
    memset(display.getFrameBuffer(), f ? 0x00 : 0xFF, display.getBufferSize());
    display.displayBuffer(HalDisplay::FULL_REFRESH);
    memset(lab.shown, f ? 0xFF : 0x00, LEVEL_BYTES);
    return "OK";
  }
  if (!strcmp(verb, "FULL")) {  // FULL mask(hex): a full refresh of `next`, black where its level's bit is set
    uint8_t mask[2];
    if (!a || parseHex(a, mask, sizeof(mask)) != sizeof(mask)) return "ERR mask";
    baseFrame(lab.next, static_cast<uint16_t>(mask[0] << 8 | mask[1]), display.getFrameBuffer());
    display.displayBuffer(HalDisplay::FULL_REFRESH);
    memcpy(lab.shown, lab.next, LEVEL_BYTES);
    return "OK";
  }
  if (!strcmp(verb, "PAGE") || !strcmp(verb, "IMAGE")) {  // `next` through the driver's own text turn / image draw
    const unsigned long t0 = millis();
    unsigned long base = t0;
    if (verb[0] == 'P') {
      uint8_t* fb = display.getFrameBuffer();
      baseFrame(lab.next, display.gray16DeepLevels(), fb);
      if (!display.beginGray16Text(fb)) return "ERR refused";
      base = millis();
      if (!display.finishGray16Text(lab.next, true)) return "ERR refused";
    } else if (!display.displayGray16Image(lab.next)) {
      return "ERR refused";
    }
    memcpy(lab.shown, lab.next, LEVEL_BYTES);
    logSerial.printf("G16LAB OK %lu ms: %lu %lu\n", millis() - t0, base - t0, millis() - base);
    return nullptr;
  }
  if (!strcmp(verb, "BW")) {  // `next` as an ordinary fast B/W frame, levels 8 up black: leaving a 16-level page
    uint8_t* fb = display.getFrameBuffer();
    for (size_t i = 0; i < PLANE_BYTES; ++i) {
      uint8_t bits = 0;
      for (int p = 0; p < 4; ++p) {
        const uint8_t pair = lab.next[i * 4 + p];
        bits = static_cast<uint8_t>(bits << 2 | (pair >> 7) << 1 | (pair >> 3 & 1));
      }
      fb[i] = static_cast<uint8_t>(~bits);
    }
    const unsigned long t0 = millis();
    display.displayBuffer(HalDisplay::FAST_REFRESH);
    logSerial.printf("G16LAB OK %lu ms: %lu\n", millis() - t0, millis() - t0);
    return nullptr;
  }
  if (!strcmp(verb, "GO")) {  // run the frames, shown -> next
    for (int i = 0; i < lab.count; ++i) buildPlanes(lab, i);
    esp_task_wdt_reset();
    unsigned long at[MAX_FRAMES + 1] = {millis()};
    for (int i = 0; i < lab.count; ++i) {
      if (i == lab.count - 1) lab.frames[i].hold = false;  // never leave the panel powered
      const Frame& frame = lab.frames[i];
      if (!display.displayLabFrame(lab.bw[i], lab.red[i], frame.tables, frame.registers, frame.registersLen,
                                   frame.hold)) {
        return "ERR refused";
      }
      at[i + 1] = millis();
      esp_task_wdt_reset();
    }
    memcpy(lab.shown, lab.next, LEVEL_BYTES);
    logSerial.printf("G16LAB OK %lu ms:", at[lab.count] - at[0]);
    for (int i = 0; i < lab.count; ++i) logSerial.printf(" %lu", at[i + 1] - at[i]);
    logSerial.printf("\n");
    return nullptr;
  }
  return "ERR verb";
}

}  // namespace

void run() {
  if (!display.supportsGray16Image() || display.getDisplayWidth() != W || display.getDisplayHeight() != H) {
    LOG_ERR("G16LAB", "needs the X4 Pro's UC8179 panel");
    return;
  }
  auto* lab = static_cast<Lab*>(heap_caps_calloc(1, sizeof(Lab), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!lab) {
    LOG_ERR("G16LAB", "malloc failed: %u bytes", static_cast<unsigned>(sizeof(Lab)));
    return;
  }
  lab->count = 1;
  {
    RenderLock lock;  // nothing else may draw while recipes are measured
    logSerial.printf("G16LAB READY\n");
    unsigned long last = millis();
    while (millis() - last < IDLE_MS) {
      esp_task_wdt_reset();
      delay(5);
      gpio.update();
      if (gpio.wasAnyPressed()) break;
      if (logSerial.available() <= 0) continue;
      last = millis();
      char line[220];
      const size_t n = logSerial.readBytesUntil('\n', line, sizeof(line) - 1);
      line[n] = '\0';
      if (n && line[n - 1] == '\r') line[n - 1] = '\0';
      if (!strcmp(line, "EXIT")) break;
      const char* reply = handle(*lab, line);
      if (reply) logSerial.printf("G16LAB %s\n", reply);
      logSerial.flush();
    }
  }
  heap_caps_free(lab);
  activityManager.requestUpdate();  // the driver owes a full refresh, which clears the bench's page
  logSerial.printf("G16LAB BYE\n");
}

}  // namespace gray16lab

#endif
