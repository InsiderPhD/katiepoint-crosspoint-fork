#include <cstdio>
#include <string>
#include <vector>

#include "src/util/LikelyKey.h"

namespace {
struct Touch {
  int x;
  int y;
};
struct Typed {
  const char* meant;
  std::vector<Touch> touches;
};

// Where two thumbs landed on the Picco while typing these words at full speed.
const std::vector<Typed> recordings = {
#include "touches.inc"
};

// The Picco's portrait layout.
constexpr const char* ROWS[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm", " "};
constexpr int FIRST_X[] = {28, 51, 98, 0};
constexpr int TOP_Y = 504;
constexpr float PITCH_X = 47;
constexpr float PITCH_Y = 66;
constexpr int LOW = 7;

char press(const std::string& before, const Touch touch) {
  LikelyKey likely(before);
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; ROWS[row][col] != '\0'; ++col) {
      float dx = touch.x - (FIRST_X[row] + col * PITCH_X);
      if (row == 3) dx = touch.x < 102 ? 102 - touch.x : touch.x > 472 ? touch.x - 472 : 0;
      likely.offer(ROWS[row][col], dx / PITCH_X, (touch.y - LOW - (TOP_Y + row * PITCH_Y)) / PITCH_Y, row, col);
    }
  }
  int row = 0;
  int col = 0;
  return likely.pick(row, col) ? ROWS[row][col] : '?';
}
}  // namespace

int main() {
  int failures = 0;
  int total = 0;
  int wrong = 0;
  for (const Typed& typed : recordings) {
    std::string got;
    for (size_t i = 0; i < typed.touches.size(); ++i) {
      got += press(got, typed.touches[i]);
      ++total;
      wrong += got[i] != typed.meant[i];
    }
    std::printf("  %s\n  %s\n", typed.meant, got.c_str());
  }
  // The nearest key alone got 33 of these wrong.
  std::printf("%d of %d touches wrong\n", wrong, total);
  if (wrong > 20) ++failures;

  // Pressed squarely, every key types itself, however unlikely it is there.
  const std::string letters = "abcdefghijklmnopqrstuvwxyz ";
  for (const char a : letters) {
    for (const char b : letters) {
      for (int row = 0; row < 4; ++row) {
        for (int col = 0; ROWS[row][col] != '\0'; ++col) {
          const int x = row == 3 ? 287 : FIRST_X[row] + col * 47;
          for (const int off : {-8, 0, 8}) {
            const char got = press({a, b}, {x + off, TOP_Y + row * 66 + LOW + off});
            if (got == ROWS[row][col]) continue;
            std::printf("FAIL '%c' after '%c%c' typed '%c'\n", ROWS[row][col], a, b, got);
            ++failures;
          }
        }
      }
    }
  }
  if (press("", {28, 511}) != 'q' || press("\xC3\xA9", {28, 511}) != 'q') ++failures;

  std::puts(failures == 0 ? "likely key: all passed" : "likely key: FAILED");
  return failures == 0 ? 0 : 1;
}
