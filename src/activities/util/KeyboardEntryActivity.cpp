#include "KeyboardEntryActivity.h"

#include <HalDisplay.h>
#include <HalGPIO.h>
#include <I18n.h>

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>

#include "MappedInputManager.h"
#include "components/ActionBar.h"
#include "components/UITheme.h"
#include "fontIds.h"
#if FREEINK_CAP_TOUCH
#include "util/LikelyKey.h"
#endif

namespace {
constexpr int PANEL_PADDING = 8;
// Key heights. Touch keys are sized for a thumb, button-driven ones only have to
// be read. Both shrink to MIN before the panel outgrows its share of the screen
// (landscape, and the five-row URL layer).
constexpr int TOUCH_KEY_HEIGHT = 60;
// How far outside the panel a touch still counts. Below it, the button hints start.
constexpr int TOUCH_SLOP_ABOVE = 12;
constexpr int TOUCH_SLOP_BELOW = 4;
// With Back and Done in the bar just below, a low press of Space reaches into it:
// the top of the bar still types, rather than submitting or dropping the text.
constexpr int TOUCH_SLOP_OVER_BAR = 16;
// Fingers land below the key they aim at, by this share of its height (measured
// at 7 px on the Picco's 60 px keys).
constexpr int TOUCH_LOW_DIVISOR = 8;
constexpr int MIN_KEY_HEIGHT = 30;
constexpr int MAX_PANEL_PERCENT = 46;

constexpr char DIGITS[] = "1234567890";
constexpr const char* LETTER_ROWS[] = {DIGITS, "qwertyuiop", "asdfghjkl", "zxcvbnm"};
// Both pages together cover every printable ASCII symbol.
constexpr const char* SYMBOL_ROWS[] = {DIGITS, "-/:;()&@\"", ".,?!'_#"};
constexpr const char* MORE_SYMBOL_ROWS[] = {DIGITS, "[]{}<>+=*", "$%^~|\\`"};

// What holding a number key types, in DIGITS order.
constexpr char DIGIT_ALTERNATIVES[] = "!@#$%^&*()";
static_assert(sizeof(DIGIT_ALTERNATIVES) == sizeof(DIGITS));

constexpr bool isLower(const char c) { return c >= 'a' && c <= 'z'; }
constexpr bool isUpper(const char c) { return c >= 'A' && c <= 'Z'; }
constexpr char swapCase(const char c) { return static_cast<char>(c ^ 0x20); }

constexpr bool isContinuationByte(const char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

#if FREEINK_CAP_TOUCH
struct AccentSet {
  char letter;
  const char* lower;
  const char* upper;
};
constexpr AccentSet ACCENTS[] = {
    {'a', "àáâäæãåā", "ÀÁÂÄÆÃÅĀ"},
    {'c', "çćč", "ÇĆČ"},
    {'e', "éèêëēęėě", "ÉÈÊËĒĘĖĚ"},
    {'i', "îïíīįì", "ÎÏÍĪĮÌ"},
    {'l', "ł", "Ł"},
    {'n', "ñń", "ÑŃ"},
    {'o', "ôöòóœøōõ", "ÔÖÒÓŒØŌÕ"},
    {'s', "ßśš", "ŚŠ"},
    {'u', "ûüùúū", "ÛÜÙÚŪ"},
    {'y', "ÿý", "ŸÝ"},
    {'z', "žźż", "ŽŹŻ"},
};

const char* accentsFor(const char c) {
  const char letter = isUpper(c) ? swapCase(c) : c;
  for (const AccentSet& set : ACCENTS) {
    if (set.letter == letter) return isUpper(c) ? set.upper : set.lower;
  }
  return nullptr;
}

// Bytes of the UTF-8 character starting at str.
size_t charLength(const char* str) {
  size_t length = 1;
  while (isContinuationByte(str[length])) ++length;
  return length;
}

int charCount(const char* str) {
  int count = 0;
  for (; *str != '\0'; str += charLength(str)) ++count;
  return count;
}
#endif
}  // namespace

void KeyboardEntryActivity::onEnter() {
  Activity::onEnter();
  cursorPos = text.length();
  layer = Layer::Letters;
  shiftState = ShiftState::Off;
  selectionVisible = !KEYBOARD_HAS_TOUCH;
#if FREEINK_CAP_TOUCH
  touchDownFired = false;
  touchDownChar = '\0';
  donePending = false;
  accents = nullptr;
#endif
  cursorMode = false;
  togglePos = false;
  passwordVisible = false;
  selectedRow = 0;
  selectedCol = 0;
  delPressCount = 0;
  hintVisible = false;
  hintShowTime = 0;
  rightHeld = false;
  rightLongHandled = false;
  savedCursorPos = 0;
  rightStartCursorPos = 0;
  // Every keystroke is a FAST paint; see HalDisplay::setFastScrubSuspended.
  display.setFastScrubSuspended(true);
  requestUpdate();
}

void KeyboardEntryActivity::onExit() {
  display.setFastScrubSuspended(false);
  Activity::onExit();
}

bool KeyboardEntryActivity::hasNumberRow() const { return !KEYBOARD_HAS_TOUCH || inputType == InputType::Url; }

bool KeyboardEntryActivity::doneInBar() const {
  return KEYBOARD_HAS_TOUCH && UITheme::getInstance().getMetrics().buttonHintsHeight > 0;
}

int KeyboardEntryActivity::rowCount() const { return layer == Layer::Letters && hasNumberRow() ? 5 : 4; }

const char* KeyboardEntryActivity::rowChars(const int row) const {
  switch (layer) {
    case Layer::Letters:
      return LETTER_ROWS[hasNumberRow() ? row : row + 1];
    case Layer::Symbols:
      return SYMBOL_ROWS[row];
    case Layer::MoreSymbols:
      return MORE_SYMBOL_ROWS[row];
    case Layer::Snippets:
      break;
  }
  return "";
}

int KeyboardEntryActivity::keyCount(const int row) const {
  if (isBottomRow(row)) {
    const int withDone = layer == Layer::Snippets ? 3 : inputType == InputType::Url ? 6 : hasNumberRow() ? 5 : 3;
    return doneInBar() ? withDone - 1 : withDone;  // Done is always the last key
  }
  if (layer == Layer::Snippets) return URL_SNIPPET_COLS;
  const int chars = static_cast<int>(strlen(rowChars(row)));
  return row == rowCount() - 2 ? chars + 2 : chars;  // Shift and Del flank the last character row
}

KeyboardEntryActivity::Key KeyboardEntryActivity::keyAt(const int row, const int col) const {
  if (row < 0 || row >= rowCount() || col < 0 || col >= keyCount(row)) return Key{};

  if (isBottomRow(row)) {
    // Without Done the other keys share out its width, so the row still fills.
    const bool noDone = doneInBar();
    const uint8_t punctuationUnits = noDone ? 10 : CHAR_UNITS;
    if (layer == Layer::Snippets) {
      const Key keys[] = {{KeyboardKeyType::Mode, '\0', "abc", noDone ? 30 : 21},
                          {KeyboardKeyType::Del, '\0', nullptr, noDone ? 30 : 18},
                          {KeyboardKeyType::Ok, '\0', tr(STR_DONE), 21}};
      return keys[col];
    }
    const Key mode{KeyboardKeyType::Mode, '\0', layer == Layer::Letters ? "123" : "abc", 12};
    const Key done{KeyboardKeyType::Ok, '\0', tr(STR_DONE), 12};
    if (inputType == InputType::Url) {
      // An address has no spaces, so the bar holds its punctuation instead.
      const Key keys[] = {mode,
                          {KeyboardKeyType::Normal, ':', nullptr, punctuationUnits},
                          {KeyboardKeyType::Normal, '/', nullptr, punctuationUnits},
                          {KeyboardKeyType::Normal, '.', nullptr, punctuationUnits},
                          {KeyboardKeyType::Mode, '\0', "URL", 18},
                          done};
      return keys[col];
    }
    if (hasNumberRow()) {
      const Key keys[] = {mode,
                          {KeyboardKeyType::Normal, ','},
                          {KeyboardKeyType::Space, ' ', nullptr, 24},
                          {KeyboardKeyType::Normal, '.'},
                          done};
      return keys[col];
    }
    const Key keys[] = {mode, {KeyboardKeyType::Space, ' ', nullptr, noDone ? 48 : 36}, done};
    return keys[col];
  }

  if (layer == Layer::Snippets) {
    return Key{KeyboardKeyType::Normal, '\0', urlSnippets[row * URL_SNIPPET_COLS + col], ROW_UNITS / URL_SNIPPET_COLS};
  }

  const char* chars = rowChars(row);
  int index = col;
  if (row == rowCount() - 2) {
    if (col == keyCount(row) - 1) return Key{KeyboardKeyType::Del, '\0', nullptr, EDGE_KEY_UNITS};
    if (col == 0) {
      if (layer == Layer::Symbols) return Key{KeyboardKeyType::Mode, '\0', "#+=", EDGE_KEY_UNITS};
      if (layer == Layer::MoreSymbols) return Key{KeyboardKeyType::Mode, '\0', "123", EDGE_KEY_UNITS};
      const KeyboardKeyType shift = shiftState == ShiftState::Off    ? KeyboardKeyType::Shift
                                    : shiftState == ShiftState::Once ? KeyboardKeyType::ShiftOnce
                                                                     : KeyboardKeyType::ShiftLocked;
      return Key{shift, '\0', nullptr, EDGE_KEY_UNITS};
    }
    --index;
  }
  const char c = chars[index];
  return Key{KeyboardKeyType::Normal, shiftState != ShiftState::Off && isLower(c) ? swapCase(c) : c};
}

KeyboardEntryActivity::KeyGrid KeyboardEntryActivity::computeKeyGrid() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageHeight = renderer.getScreenHeight();
  const int rows = rowCount();
  const int gaps = (rows - 1) * metrics.keyboardKeySpacing + PANEL_PADDING * 2;
  const int wanted = KEYBOARD_HAS_TOUCH ? TOUCH_KEY_HEIGHT : metrics.keyboardKeyHeight;
  const int keyHeight =
      std::max(MIN_KEY_HEIGHT, std::min(wanted, (pageHeight * MAX_PANEL_PERCENT / 100 - gaps) / rows));
  const int panelHeight = rows * keyHeight + gaps;
  const int bottom = pageHeight - metrics.buttonHintsHeight - (metrics.buttonHintsHeight > 0 ? 4 : 0);
  return KeyGrid{Rect{0, bottom - panelHeight, renderer.getScreenWidth(), panelHeight}, keyHeight, rows};
}

Rect KeyboardEntryActivity::keyRect(const KeyGrid& grid, const int row, const int col) const {
  const int gap = UITheme::getInstance().getMetrics().keyboardKeySpacing;
  int total = 0;
  int before = 0;
  const int count = keyCount(row);
  for (int i = 0; i < count; ++i) {
    if (i == col) before = total;
    total += keyAt(row, i).units;
  }
  const int start = (ROW_UNITS - total) / 2 + before;  // a short row is centred
  // Both edges round from the same origin, so neighbours never drift apart.
  const int span = grid.panel.width - PANEL_PADDING * 2 + gap;
  const int left = grid.panel.x + PANEL_PADDING + start * span / ROW_UNITS;
  const int right = grid.panel.x + PANEL_PADDING + (start + keyAt(row, col).units) * span / ROW_UNITS - gap;
  return Rect{left, grid.panel.y + PANEL_PADDING + row * (grid.keyHeight + gap), right - left, grid.keyHeight};
}

void KeyboardEntryActivity::setLayer(const Layer next) {
  // Keep the selection on the key that was pressed: rows are counted from the
  // bottom, because the letter layer may have one more on top.
  const int fromBottom = rowCount() - 1 - selectedRow;
  layer = next;
  shiftState = ShiftState::Off;
  selectedRow = std::clamp(rowCount() - 1 - fromBottom, 0, rowCount() - 1);
  selectedCol = std::clamp(selectedCol, 0, keyCount(selectedRow) - 1);
}

void KeyboardEntryActivity::moveRow(const int delta) {
  if (!selectionVisible) {
    selectionVisible = true;
    return;
  }
  // Rows differ in key count and width, so go to whichever key is closest.
  const KeyGrid grid = computeKeyGrid();
  const Rect from = keyRect(grid, selectedRow, selectedCol);
  const int center = from.x + from.width / 2;
  selectedRow = (selectedRow + delta + rowCount()) % rowCount();
  int bestDistance = INT_MAX;
  const int count = keyCount(selectedRow);
  for (int col = 0; col < count; ++col) {
    const Rect key = keyRect(grid, selectedRow, col);
    const int distance = std::max({key.x - center, center - (key.x + key.width), 0});
    if (distance < bestDistance) {
      bestDistance = distance;
      selectedCol = col;
    }
  }
}

void KeyboardEntryActivity::moveCol(const int delta) {
  if (!selectionVisible) {
    selectionVisible = true;
    return;
  }
  const int count = keyCount(selectedRow);
  selectedCol = (selectedCol + delta + count) % count;
}

char KeyboardEntryActivity::alternativeFor(const char c) const {
  if (layer != Layer::Letters || c == '\0') return '\0';
  if (isLower(c) || isUpper(c)) return swapCase(c);
  const char* digit = strchr(DIGITS, c);
  return digit != nullptr ? DIGIT_ALTERNATIVES[digit - DIGITS] : '\0';
}

size_t KeyboardEntryActivity::previousCharStart(size_t pos) const {
  pos = std::min(pos, text.length());
  if (pos == 0) return 0;
  --pos;
  while (pos > 0 && isContinuationByte(text[pos])) --pos;
  return pos;
}

size_t KeyboardEntryActivity::nextCharStart(size_t pos) const {
  if (pos >= text.length()) return text.length();
  ++pos;
  while (pos < text.length() && isContinuationByte(text[pos])) ++pos;
  return pos;
}

bool KeyboardEntryActivity::insertText(const char* str, const size_t length) {
  if (maxLength != 0 && text.length() + length > maxLength) return false;
  cursorPos = std::min(cursorPos, text.length());
  text.insert(cursorPos, str, length);
  cursorPos += length;
  return true;
}

void KeyboardEntryActivity::eraseBeforeCursor() {
  const size_t start = previousCharStart(cursorPos);
  text.erase(start, cursorPos - start);
  cursorPos = start;
}

bool KeyboardEntryActivity::handleKeyPress() {
  const Key key = keyAt(selectedRow, selectedCol);
  if (key.type != KeyboardKeyType::Del) {
    delPressCount = 0;
    hintVisible = false;
  }

  switch (key.type) {
    case KeyboardKeyType::Shift:
      shiftState = ShiftState::Once;
      return true;
    case KeyboardKeyType::ShiftOnce:
      shiftState = ShiftState::Locked;
      return true;
    case KeyboardKeyType::ShiftLocked:
      shiftState = ShiftState::Off;
      return true;
    case KeyboardKeyType::Mode:
      // Three keys change layer: the one beside Space, the one that pages
      // between the symbols in Shift's place, and "URL" in an address field.
      if (!isBottomRow(selectedRow)) {
        setLayer(layer == Layer::Symbols ? Layer::MoreSymbols : Layer::Symbols);
      } else if (selectedCol > 0) {
        setLayer(Layer::Snippets);
        selectedCol = 0;  // "abc"; the same column is Done here, one press from submitting
      } else {
        setLayer(layer == Layer::Letters ? Layer::Symbols : Layer::Letters);
      }
      return true;
    case KeyboardKeyType::Del:
      delPressCount++;
      if (delPressCount >= 2) {
        hintVisible = true;
        hintShowTime = millis();
      }
      eraseBeforeCursor();
      return true;
    case KeyboardKeyType::Ok:
      onComplete(text);
      return false;
    case KeyboardKeyType::Space:
    case KeyboardKeyType::Normal:
      break;
  }

  if (key.ch == '\0') {
    if (key.label != nullptr) insertText(key.label, strlen(key.label));
    return true;
  }
  insertChar(key.ch);
  if (shiftState == ShiftState::Once) shiftState = ShiftState::Off;
  return true;
}

#if FREEINK_CAP_TOUCH
bool KeyboardEntryActivity::hitTestKey(const int lx, const int ly, int& row, int& col) const {
  const KeyGrid grid = computeKeyGrid();
  const Rect& panel = grid.panel;
  const int slopBelow = doneInBar() ? TOUCH_SLOP_OVER_BAR : TOUCH_SLOP_BELOW;
  if (lx < panel.x || lx >= panel.x + panel.width || ly < panel.y - TOUCH_SLOP_ABOVE ||
      ly >= panel.y + panel.height + slopBelow) {
    return false;
  }

  // Nearest key rather than the one under the finger, so the gutters and the
  // indents beside a short row still type something.
  const int pitch = grid.keyHeight + UITheme::getInstance().getMetrics().keyboardKeySpacing;
  const int aimedY = ly - grid.keyHeight / TOUCH_LOW_DIVISOR;
  row = std::clamp((aimedY - panel.y - PANEL_PADDING) / pitch, 0, grid.rows - 1);
  int bestDistance = INT_MAX;
  const int count = keyCount(row);
  for (int i = 0; i < count; ++i) {
    const Rect key = keyRect(grid, row, i);
    const int distance = std::max({key.x - lx, lx - (key.x + key.width), 0});
    if (distance < bestDistance) {
      bestDistance = distance;
      col = i;
    }
  }
  return true;
}

bool KeyboardEntryActivity::likelyKey(const int lx, const int ly, int& row, int& col) const {
  if (!hitTestKey(lx, ly, row, col)) return false;
  // Only prose follows the letter odds, and they are English.
  if (layer != Layer::Letters || inputType != InputType::Text || I18N.getLanguage() != Language::EN) return true;
  const auto isCandidate = [](const Key& key) {
    return key.type == KeyboardKeyType::Space ||
           (key.type == KeyboardKeyType::Normal && (isLower(key.ch) || isUpper(key.ch)));
  };
  if (!isCandidate(keyAt(row, col))) return true;

  const KeyGrid grid = computeKeyGrid();
  const int gap = UITheme::getInstance().getMetrics().keyboardKeySpacing;
  const float pitchX = static_cast<float>((grid.panel.width - PANEL_PADDING * 2 + gap) * CHAR_UNITS) / ROW_UNITS;
  const float pitchY = static_cast<float>(grid.keyHeight + gap);
  const int aimedY = ly - grid.keyHeight / TOUCH_LOW_DIVISOR;

  LikelyKey choice(std::string_view(text).substr(0, std::min(cursorPos, text.length())));
  const int nearestRow = row;
  for (int r = std::max(0, nearestRow - 1); r <= std::min(grid.rows - 1, nearestRow + 1); ++r) {
    for (int c = 0; c < keyCount(r); ++c) {
      const Key key = keyAt(r, c);
      if (!isCandidate(key)) continue;
      const Rect rect = keyRect(grid, r, c);
      const int dx = key.type == KeyboardKeyType::Space ? std::max({rect.x - lx, lx - (rect.x + rect.width), 0})
                                                        : lx - (rect.x + rect.width / 2);
      const int dy = aimedY - (rect.y + rect.height / 2);
      choice.offer(key.ch, static_cast<float>(dx) / pitchX, static_cast<float>(dy) / pitchY, r, c);
    }
  }
  return choice.pick(row, col);
}

Rect KeyboardEntryActivity::accentRect(const KeyGrid& grid, const int index, const int count) const {
  const int gap = UITheme::getInstance().getMetrics().keyboardKeySpacing;
  const int span = grid.panel.width - PANEL_PADDING * 2 + gap;
  const int start = (ROW_UNITS - count * CHAR_UNITS) / 2 + index * CHAR_UNITS;
  const int left = PANEL_PADDING + start * span / ROW_UNITS;
  const int right = PANEL_PADDING + (start + CHAR_UNITS) * span / ROW_UNITS - gap;
  return Rect{left, grid.panel.y - PANEL_PADDING - grid.keyHeight, right - left, grid.keyHeight};
}

bool KeyboardEntryActivity::pressAccentAt(const int lx, const int ly) {
  if (accents == nullptr) return false;
  const KeyGrid grid = computeKeyGrid();
  const int count = charCount(accents);
  const char* accent = accents;
  for (int i = 0; i < count; ++i, accent += charLength(accent)) {
    const Rect key = accentRect(grid, i, count);
    if (lx < key.x || lx >= key.x + key.width || ly < key.y || ly >= key.y + key.height) continue;
    // Take the plain letter back only if the accent, two bytes to its one, fits.
    const size_t length = charLength(accent);
    if (maxLength == 0 || text.length() - 1 + length <= maxLength) {
      eraseBeforeCursor();
      insertText(accent, length);
    }
    return true;
  }
  return false;
}

bool KeyboardEntryActivity::handleTouchInput() {
  int lx = 0;
  int ly = 0;
  int row = 0;
  int col = 0;

  // Long press first: it fires while the finger is still down, after the down
  // edge below has already pressed the key. A held letter offers its accents, or
  // becomes its other case if it has none; a held digit becomes its symbol; a
  // held Del clears everything. The lift is ignored either way (the key already
  // fired on the down edge), so no suppressTouchContact() is needed.
  if (mappedInput.wasTouchLongPressPoint(lx, ly) && hitTestKey(lx, ly, row, col)) {
    const char typed = touchDownChar;
    touchDownChar = '\0';
    if (typed != '\0') {
      // From the character typed, not the key: a one-shot Shift is spent by now.
      accents = inputType == InputType::Url ? nullptr : accentsFor(typed);
      const char alt = accents == nullptr ? alternativeFor(typed) : '\0';
      if (alt != '\0') {
        eraseBeforeCursor();
        insertChar(alt);
      }
      if (accents != nullptr || alt != '\0') requestUpdate();
      return true;
    }
    if (keyAt(row, col).type == KeyboardKeyType::Del && !text.empty()) {
      text.clear();
      cursorPos = 0;
      delPressCount = 0;
      hintVisible = false;
      requestUpdate();
      return true;
    }
  }

  // Touch-down: press the key now rather than on lift. Done is the exception: it
  // finishes the activity, and a contact still down when the next screen takes
  // over would lift there as a tap on whatever sits under the finger. It stays
  // on the lift path below, which is also where every other key used to fire.
  bool overlapping = false;
  if (mappedInput.wasTouchLandedPoint(lx, ly, overlapping)) {
    touchDownFired = false;
    touchDownChar = '\0';
    donePending = false;
    if (accents != nullptr) {
      // The row takes one touch: an accent, or anything else dismisses it and
      // still presses the key it landed on.
      touchDownFired = pressAccentAt(lx, ly);
      accents = nullptr;
      requestUpdate();
      if (touchDownFired) return true;
    }
    if (!likelyKey(lx, ly, row, col)) {
      // Done in the bar runs on its own tap, unless another finger is down.
      MappedInputManager::Button button;
      donePending = overlapping && doneInBar() && ActionBar::hitTest(lx, ly, button) &&
                    button == MappedInputManager::Button::Right;
      return true;
    }
    // Over the bar, the lift would also press Back or Done.
    MappedInputManager::Button button;
    if (ActionBar::hitTest(lx, ly, button)) mappedInput.suppressTouchContact();
    if (keyAt(row, col).type == KeyboardKeyType::Ok) {
      // A quick tap may land and lift in the same poll, so look for its tap now.
      donePending = overlapping;
      return overlapping || !mappedInput.wasTapPoint(lx, ly) ? true : pressTouchedKey(row, col);
    }
    touchDownFired = true;
    return pressTouchedKey(row, col);
  }

  if (donePending && !mappedInput.hasTouchContacts()) {
    onComplete(text);
    return false;
  }

  if (!mappedInput.wasTapPoint(lx, ly)) {
    return true;
  }
  if (touchDownFired) {
    // This contact's lift; its key already fired on the down edge.
    touchDownFired = false;
    return true;
  }
  if (!likelyKey(lx, ly, row, col)) {
    return true;
  }
  return pressTouchedKey(row, col);
}

bool KeyboardEntryActivity::pressTouchedKey(const int row, const int col) {
  // A touch is a direct pointer action, so it leaves the button-driven cursor
  // mode rather than being interpreted inside it.
  if (cursorMode) {
    cursorMode = false;
    togglePos = false;
    passwordVisible = false;
    hintVisible = false;
  }

  selectedRow = row;
  selectedCol = col;
  selectionVisible = true;
  const size_t lengthBefore = text.length();
  const Key key = keyAt(row, col);
  const bool stillActive = handleKeyPress();
  if (key.type == KeyboardKeyType::Normal && text.length() == lengthBefore + 1) touchDownChar = key.ch;
  if (stillActive) {
    requestUpdate();
    return true;
  }
  return false;  // Done pressed: the activity has finished.
}
#endif

void KeyboardEntryActivity::loop() {
#if FREEINK_CAP_TOUCH
  // Direct tap-to-type. Handled before the button paths: a consumed tap already
  // pressed a key, and Ok may have finished the activity.
  if (!handleTouchInput()) {
    return;
  }
  // Nothing but the bar's Done slot presses Right on a touch board. A touch that
  // typed is not Done, even one so quick that its lift beat the suppression.
  if (doneInBar() && !touchDownFired && mappedInput.wasPressed(MappedInputManager::Button::Right)) {
    onComplete(text);
    return;
  }
  // The accent row is touch-only. A button (or the swipe standing in for one)
  // dismisses it and does nothing else.
  if (accents != nullptr) {
    if (mappedInput.wasAnyPressed()) {
      accents = nullptr;
      requestUpdate();
    }
    return;
  }
#endif

  if (!cursorMode && mappedInput.wasPressed(MappedInputManager::Button::Up)) {
    upHeld = true;
    upLongHandled = false;
  }

  if (upHeld && !upLongHandled && mappedInput.isPressed(MappedInputManager::Button::Up) &&
      mappedInput.getHeldTime() > LONG_PRESS_MS) {
    cursorMode = true;
    upLongHandled = true;
    hintVisible = true;
    hintShowTime = millis();
    requestUpdate();
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Up)) {
    if (upHeld && !upLongHandled && !cursorMode) {
      moveRow(-1);
      requestUpdate();
    }
    upHeld = false;
    upLongHandled = false;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Down)) {
    downHeld = true;
    if (cursorMode) {
      togglePos = false;
      passwordVisible = false;
      cursorMode = false;
      hintVisible = false;
      downLongHandled = true;
      requestUpdate();
    } else {
      downLongHandled = false;
    }
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    if (downHeld && !downLongHandled && !cursorMode) {
      moveRow(1);
      requestUpdate();
    }
    downHeld = false;
    downLongHandled = false;
  }

  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left}, [this] {
    if (cursorMode) return;
    moveCol(-1);
    requestUpdate();
  });

  if (mappedInput.wasReleased(MappedInputManager::Button::Left)) {
    if (cursorMode) {
      if (togglePos) {
        cursorPos = savedCursorPos;
        togglePos = false;
        requestUpdate();
      } else if (cursorPos > 0) {
        cursorPos = previousCharStart(cursorPos);
        requestUpdate();
      }
    }
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Right)) {
    if (cursorMode && inputType == InputType::Password && !togglePos) {
      rightHeld = true;
      rightLongHandled = false;
      rightStartCursorPos = cursorPos;
    }
  }

  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right}, [this] {
    if (cursorMode) return;
    moveCol(1);
    requestUpdate();
  });

  if (rightHeld && !rightLongHandled && mappedInput.isPressed(MappedInputManager::Button::Right) &&
      mappedInput.getHeldTime() > LONG_PRESS_MS) {
    if (cursorMode && inputType == InputType::Password && !togglePos) {
      savedCursorPos = rightStartCursorPos;
      togglePos = true;
      rightLongHandled = true;
      requestUpdate();
    }
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Right)) {
    if (cursorMode && inputType == InputType::Password) {
      rightHeld = false;
      rightLongHandled = false;
    }
    if (cursorMode && !togglePos && cursorPos < text.length()) {
      cursorPos = nextCharStart(cursorPos);
      requestUpdate();
    }
    if (cursorMode) return;
    rightHeld = false;
    rightLongHandled = false;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    confirmHeld = true;
    confirmLongHandled = false;
  }

  if (confirmHeld && !confirmLongHandled && mappedInput.isPressed(MappedInputManager::Button::Confirm) &&
      mappedInput.getHeldTime() > DEL_LONG_PRESS_MS && keyAt(selectedRow, selectedCol).type == KeyboardKeyType::Del) {
    text.clear();
    cursorPos = 0;
    confirmLongHandled = true;
    requestUpdate();
  }

  if (confirmHeld && !confirmLongHandled && mappedInput.isPressed(MappedInputManager::Button::Confirm) &&
      mappedInput.getHeldTime() > LONG_PRESS_MS) {
    const char alt = alternativeFor(keyAt(selectedRow, selectedCol).ch);
    if (alt != '\0') {
      insertChar(alt);
      if (shiftState == ShiftState::Once) shiftState = ShiftState::Off;
      requestUpdate();
      confirmLongHandled = true;
    }
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (confirmHeld && !confirmLongHandled && !cursorMode) {
      if (handleKeyPress()) {
        requestUpdate();
      }
    } else if (confirmHeld && !confirmLongHandled && cursorMode && inputType == InputType::Password && togglePos) {
      passwordVisible = !passwordVisible;
      requestUpdate();
    }
    confirmHeld = false;
    confirmLongHandled = false;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    onCancel();
  }

  if (hintVisible && !cursorMode && millis() - hintShowTime > 4000) {
    hintVisible = false;
    requestUpdate();
  }
}

void KeyboardEntryActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const auto& metrics = UITheme::getInstance().getMetrics();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, title.c_str());

  const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int inputStartY =
      metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing + metrics.verticalSpacing * 4;
  int inputHeight = 0;

  std::string displayText;
  if (inputType == InputType::Password && !passwordVisible) {
    // Reveal the whole code point before the cursor, never a lone UTF-8 byte
    // (a trailing "ú" used to show as a replacement glyph). Byte offsets stay
    // aligned with text. Cursor mode reveals nothing here; the block cursor
    // draws the actual character itself.
    const size_t revealEnd = cursorMode ? 0 : std::min(cursorPos, text.length());
    const size_t revealStart = previousCharStart(revealEnd);
    displayText = text;
    for (size_t i = 0; i < displayText.length(); i++) {
      if (i < revealStart || i >= revealEnd) {
        displayText[i] = '*';
      }
    }
  } else {
    displayText = text;
  }

  const bool isPassword = (inputType == InputType::Password);
  int availableWidth = pageWidth;
  if (!KEYBOARD_HAS_TOUCH && gpio.sideKeysAreLeftRight()) {
    // X3: side hint boxes sit on both screen edges — keep the field clear of them.
    availableWidth -= 2 * metrics.sideButtonHintsWidth;
  }
  const int effectiveMargin = (pageWidth - availableWidth * metrics.keyboardTextFieldWidthPercent / 100) / 2;
  const int toggleGap = isPassword ? 4 : 0;
  const int toggleReserve = isPassword ? std::max(renderer.getTextWidth(UI_12_FONT_ID, "[abc]"),
                                                  renderer.getTextWidth(UI_12_FONT_ID, "[***]")) +
                                             toggleGap
                                       : 0;
  const int textAreaWidth = pageWidth - 2 * effectiveMargin - toggleReserve;
  const int maxLineWidth = textAreaWidth;
  const bool centerText = metrics.keyboardCenteredText;

  int cursorCharWidth = 6;
  const size_t cursorCharBytes = nextCharStart(cursorPos) - std::min(cursorPos, text.length());
  if (cursorPos < text.length()) {
    int w = renderer.getTextWidth(UI_12_FONT_ID, text.substr(cursorPos, cursorCharBytes).c_str());
    if (w > cursorCharWidth) cursorCharWidth = w;
  }

  int lineStartIdx = 0;
  int lineEndIdx = displayText.length();
  int textWidth = 0;
  int cursorPixelX = effectiveMargin;
  int cursorLineY = inputStartY;
  bool cursorDrawn = false;

  while (true) {
    std::string lineText = displayText.substr(lineStartIdx, lineEndIdx - lineStartIdx);
    textWidth = renderer.getTextAdvanceX(UI_12_FONT_ID, lineText.c_str(), EpdFontFamily::REGULAR);
    if (textWidth <= maxLineWidth) {
      const bool isLastLine = (lineEndIdx == static_cast<int>(displayText.length()));
      bool isCursorLine = false;
      if (!cursorDrawn && cursorPos >= lineStartIdx &&
          (isLastLine ? cursorPos <= lineEndIdx : cursorPos < lineEndIdx)) {
        std::string beforeCursor;
        if (isPassword && !passwordVisible && cursorMode) {
          beforeCursor = std::string(cursorPos - lineStartIdx, '*');
        } else {
          beforeCursor = displayText.substr(lineStartIdx, cursorPos - lineStartIdx);
        }
        int beforeWidth = renderer.getTextAdvanceX(UI_12_FONT_ID, beforeCursor.c_str(), EpdFontFamily::REGULAR);
        int kernOffset = 0;
        if (cursorPos < displayText.length()) {
          std::string beforeAndCursor = beforeCursor + displayText.substr(cursorPos, cursorCharBytes);
          int beforeAndCursorWidth =
              renderer.getTextAdvanceX(UI_12_FONT_ID, beforeAndCursor.c_str(), EpdFontFamily::REGULAR);
          int charAdvance = renderer.getTextAdvanceX(
              UI_12_FONT_ID, displayText.substr(cursorPos, cursorCharBytes).c_str(), EpdFontFamily::REGULAR);
          kernOffset = beforeAndCursorWidth - beforeWidth - charAdvance;
        }
        if (centerText) {
          cursorPixelX = effectiveMargin + (maxLineWidth - textWidth) / 2 + beforeWidth + kernOffset;
        } else {
          cursorPixelX = effectiveMargin + beforeWidth + kernOffset;
        }
        cursorLineY = inputStartY + inputHeight;
        cursorDrawn = true;
        isCursorLine = true;
      }

      const int lineStartX = centerText ? effectiveMargin + (maxLineWidth - textWidth) / 2 : effectiveMargin;
      if (isCursorLine && cursorMode && isPassword && !passwordVisible && !togglePos) {
        // Draw text in 3 parts to avoid block cursor overflowing onto next char.
        // displayText uses '*' for all chars; actual char may be wider than '*'.
        // Part 1: chars before cursor position
        const std::string part1 = displayText.substr(lineStartIdx, cursorPos - lineStartIdx);
        renderer.drawText(UI_12_FONT_ID, lineStartX, inputStartY + inputHeight, part1.c_str());
        // Part 2: skip cursor slot (block + actual char drawn later)
        // Part 3: chars after cursor position (skip char under cursor), starting at cursorPixelX + cursorCharWidth
        const int afterStart = static_cast<int>(cursorPos + cursorCharBytes);
        const int afterEnd = lineEndIdx;
        if (afterStart < afterEnd) {
          const std::string part3 = displayText.substr(afterStart, afterEnd - afterStart);
          renderer.drawText(UI_12_FONT_ID, cursorPixelX + cursorCharWidth, inputStartY + inputHeight, part3.c_str());
        }
      } else {
        renderer.drawText(UI_12_FONT_ID, lineStartX, inputStartY + inputHeight, lineText.c_str());
      }
      if (lineEndIdx == displayText.length()) {
        break;
      }

      inputHeight += lineHeight;
      lineStartIdx = lineEndIdx;
      lineEndIdx = displayText.length();
    } else {
      do {
        lineEndIdx -= 1;
      } while (lineEndIdx > lineStartIdx + 1 && isContinuationByte(displayText[lineEndIdx]));
    }
  }

  const int fieldWidth = (inputHeight > 0) ? maxLineWidth : textWidth;
  const int lineMargin = effectiveMargin;
  GUI.drawTextField(renderer, Rect{0, inputStartY, pageWidth, inputHeight}, fieldWidth, cursorMode, lineMargin,
                    pageWidth - 2 * lineMargin);

  if (cursorMode && !togglePos && cursorPos <= displayText.length()) {
    static constexpr int blockPadding = 1;
    renderer.fillRect(cursorPixelX - blockPadding, cursorLineY, cursorCharWidth + blockPadding * 2, lineHeight, true);
    if (cursorPos < text.length()) {
      renderer.drawText(UI_12_FONT_ID, cursorPixelX, cursorLineY, text.substr(cursorPos, cursorCharBytes).c_str(),
                        false);
    }
  } else if (cursorPos <= displayText.length()) {
    static constexpr int serifW = 3;
    const int cX = cursorPixelX;
    const int cY = cursorLineY;
    const int cBottom = cursorLineY + lineHeight - 1;
    renderer.fillRect(cX, cY, 2, lineHeight, true);
    renderer.drawLine(cX - serifW, cY, cX - 1, cY, 2, true);
    renderer.drawLine(cX + 1, cY, cX + serifW, cY, 2, true);
    renderer.drawLine(cX - serifW, cBottom, cX - 1, cBottom, 2, true);
    renderer.drawLine(cX + 1, cBottom, cX + serifW, cBottom, 2, true);
  }

  if (isPassword) {
    const char* toggleLabel = passwordVisible ? "[***]" : "[abc]";
    const int toggleWidth = renderer.getTextWidth(UI_12_FONT_ID, toggleLabel);
    const int toggleX = pageWidth - effectiveMargin - toggleWidth;
    const int toggleY = inputStartY + inputHeight;
    const bool toggleSelected = cursorMode && togglePos;

    if (toggleSelected) {
      renderer.fillRect(toggleX - 2, toggleY, toggleWidth + 5, lineHeight + 3, true);
      renderer.drawText(UI_12_FONT_ID, toggleX, toggleY, toggleLabel, false);
    } else {
      renderer.drawText(UI_12_FONT_ID, toggleX, toggleY, toggleLabel, true);
    }
  }

  if (hintVisible && !text.empty()) {
    const int hintLh = renderer.getLineHeight(SMALL_FONT_ID);
    const int underlineY = inputStartY + inputHeight + lineHeight + metrics.verticalSpacing;
    const int hintY = underlineY + 4;
    if (cursorMode) {
      int hintLineY = hintY;
      if (inputType == InputType::Password && togglePos) {
        renderer.drawCenteredText(
            SMALL_FONT_ID, hintLineY,
            passwordVisible ? tr(STR_KB_HINT_TOGGLE_HIDE_PASSWORD) : tr(STR_KB_HINT_TOGGLE_SHOW_PASSWORD), true);
        hintLineY += hintLh;
        renderer.drawCenteredText(SMALL_FONT_ID, hintLineY, tr(STR_KB_HINT_RETURN_CURSOR), true);
      } else {
        renderer.drawCenteredText(SMALL_FONT_ID, hintLineY, tr(STR_KB_HINT_MOVE_CURSOR), true);
        hintLineY += hintLh;
        if (inputType == InputType::Password) {
          const char* passTip = passwordVisible ? tr(STR_KB_HINT_HIDE_PASSWORD) : tr(STR_KB_HINT_SHOW_PASSWORD);
          renderer.drawCenteredText(SMALL_FONT_ID, hintLineY, passTip, true);
        }
      }
    } else {
      renderer.drawCenteredText(SMALL_FONT_ID, hintY, tr(STR_KB_HINT_EDIT_ENTRY), true);
    }
  }

  const KeyGrid grid = computeKeyGrid();

  // The standing tips are all about the Select and Up/Down buttons, which a
  // touch keyboard does not need explained.
#if !FREEINK_CAP_TOUCH
  const int tipsLh = renderer.getLineHeight(SMALL_FONT_ID);
  const int underlineBottom = inputStartY + inputHeight + lineHeight + metrics.verticalSpacing + 4;
  const char* tips[3];
  int tipCount = 0;
  if (cursorMode) {
    tips[tipCount++] = tr(STR_KB_HINT_RETURN_KEYBOARD);
  } else {
    if (layer == Layer::Snippets) {
      tips[tipCount++] = tr(STR_KB_HINT_EXIT_URL_MODE);
    } else if (layer == Layer::Letters) {
      tips[tipCount++] =
          shiftState != ShiftState::Off ? tr(STR_KB_HINT_LOWER_SECONDARY) : tr(STR_KB_HINT_UPPER_SECONDARY);
      if (inputType == InputType::Url) tips[tipCount++] = tr(STR_KB_HINT_URL_SNIPPETS);
    }
    if (!text.empty()) tips[tipCount++] = tr(STR_KB_HINT_CLEAR_TEXT);
  }
  if (tipCount > 0) {
    int y = (underlineBottom + grid.panel.y) / 2 - (tipCount + 1) * tipsLh / 2;
    renderer.drawCenteredText(SMALL_FONT_ID, y, tr(STR_KB_TIPS), true);
    for (int i = 0; i < tipCount; ++i) {
      y += tipsLh;
      renderer.drawCenteredText(SMALL_FONT_ID, y, tips[i], true);
    }
  }
#endif

  drawKeys(grid);
#if FREEINK_CAP_TOUCH
  if (accents != nullptr) drawAccents(grid);
#endif

  const bool barDone = doneInBar();
  const auto labels = barDone
                          ? mappedInput.mapLabels(tr(STR_BACK), "", "", tr(STR_DONE))
                          : mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4, /*allSlots=*/barDone);

  // Keys are tapped directly on a touch board, so its side keys need no label.
  if (!KEYBOARD_HAS_TOUCH) GUI.drawSideButtonHints(renderer, ">", "<");

  if (SETTINGS.darkMode) renderer.invertScreen();
  renderer.displayBuffer();
}

void KeyboardEntryActivity::drawKeys(const KeyGrid& grid) const {
  GUI.drawKeyboardPanel(renderer, grid.panel);
  for (int row = 0; row < grid.rows; ++row) {
    const int count = keyCount(row);
    for (int col = 0; col < count; ++col) {
      const Key key = keyAt(row, col);
      const bool selected = selectionVisible && row == selectedRow && col == selectedCol;
      // Done is ink at rest on a touch board, as the way out. With buttons a
      // second ink key would read as a second selection.
      const bool primary = KEYBOARD_HAS_TOUCH && key.type == KeyboardKeyType::Ok;
      KeyboardKeyLook look = KeyboardKeyLook::Plain;
      if (selected) {
        look = cursorMode || primary ? KeyboardKeyLook::Ring : KeyboardKeyLook::Ink;
      } else if (primary) {
        look = KeyboardKeyLook::Ink;
      }

      const char chars[2] = {key.ch, '\0'};
      const char held[2] = {row == 0 && hasNumberRow() ? alternativeFor(key.ch) : '\0', '\0'};
      GUI.drawKeyboardKey(renderer, keyRect(grid, row, col), key.label != nullptr ? key.label : chars, key.type, look,
                          held);
    }
  }
}

#if FREEINK_CAP_TOUCH
void KeyboardEntryActivity::drawAccents(const KeyGrid& grid) const {
  const int height = grid.keyHeight + PANEL_PADDING * 2;
  renderer.fillRect(grid.panel.x, grid.panel.y - height, grid.panel.width, height, false);
  const int count = charCount(accents);
  const char* accent = accents;
  for (int i = 0; i < count; ++i) {
    char label[5] = {};
    const size_t length = std::min(charLength(accent), sizeof(label) - 1);
    memcpy(label, accent, length);
    GUI.drawKeyboardKey(renderer, accentRect(grid, i, count), label, KeyboardKeyType::Normal, KeyboardKeyLook::Outline);
    accent += length;
  }
}
#endif

void KeyboardEntryActivity::onComplete(std::string text) {
  setResult(KeyboardResult{std::move(text)});
  finish();
}

void KeyboardEntryActivity::onCancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}
