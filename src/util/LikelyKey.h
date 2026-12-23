#pragma once

#include <cstddef>
#include <string_view>

#include "LetterOdds.h"

// Decides which key a touch near the border between keys was meant for, from how
// far it is from each and how likely each letter is after what is already typed.
// Fingers scatter by about a third of a key around their target, so the nearest
// key alone is wrong for roughly one touch in eight at typing speed.
//
// Offer it every candidate, then read the pick. A touch near the middle of a key
// always gets that key, so any text can still be typed. The letter odds are English.
class LikelyKey {
 public:
  // before: the text in front of the cursor.
  explicit LikelyKey(const std::string_view before)
      : context((letterIndex(before, 2) * LETTERS + letterIndex(before, 1)) * LETTERS) {}

  // dx, dy: distance from the key's centre (from its middle line for a wide key),
  // in keys: 1 is the next key along, or the next row.
  void offer(const char key, const float dx, const float dy, const int row, const int col) {
    float cost = (dx * dx / (SPREAD_X * SPREAD_X) + dy * dy / (SPREAD_Y * SPREAD_Y)) / 2;
    if (dx * dx < CENTER_X * CENTER_X && dy * dy < CENTER_Y * CENTER_Y) {
      cost -= ALWAYS;
    } else {
      const int index = context + letterIndex(key);
      cost += LETTER_COST_STEP * static_cast<float>((LETTER_COSTS[index / 2] >> (index % 2 * 4)) & 0x0F);
    }
    if (found && cost >= bestCost) return;
    found = true;
    bestCost = cost;
    bestRow = row;
    bestCol = col;
  }

  bool pick(int& row, int& col) const {
    if (!found) return false;
    row = bestRow;
    col = bestCol;
    return true;
  }

 private:
  static constexpr int LETTERS = 27;
  // Measured over 224 touches on the Picco, two thumbs at full speed.
  static constexpr float SPREAD_X = 0.34f;
  static constexpr float SPREAD_Y = 0.24f;
  static constexpr float CENTER_X = 0.21f;
  static constexpr float CENTER_Y = 0.2f;
  static constexpr float ALWAYS = 1000.0f;

  static constexpr int letterIndex(const char c) {
    if (c >= 'a' && c <= 'z') return c - 'a';
    if (c >= 'A' && c <= 'Z') return c - 'A';
    return LETTERS - 1;  // anything else starts a word, as a space does
  }
  static constexpr int letterIndex(const std::string_view text, const size_t fromEnd) {
    return text.length() < fromEnd ? LETTERS - 1 : letterIndex(text[text.length() - fromEnd]);
  }

  int context;
  bool found = false;
  float bestCost = 0;
  int bestRow = 0;
  int bestCol = 0;
};
