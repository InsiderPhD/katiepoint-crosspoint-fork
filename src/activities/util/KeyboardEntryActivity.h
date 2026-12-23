#pragma once
#include <GfxRenderer.h>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>

#include "../Activity.h"
#include "components/themes/BaseTheme.h"
#include "util/ButtonNavigator.h"

// FREEINK_CAP_TOUCH as a constant, for choices both kinds of board compile.
#if FREEINK_CAP_TOUCH
inline constexpr bool KEYBOARD_HAS_TOUCH = true;
#else
inline constexpr bool KEYBOARD_HAS_TOUCH = false;
#endif

enum class InputType { Text, Password, Url };

class KeyboardEntryActivity : public Activity {
 public:
  explicit KeyboardEntryActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                 std::string title = "Enter Text", std::string initialText = "",
                                 const size_t maxLength = 0, InputType inputType = InputType::Text)
      : Activity("KeyboardEntry", renderer, mappedInput),
        title(std::move(title)),
        text(std::move(initialText)),
        maxLength(maxLength),
        inputType(inputType) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // The keyboard hit-tests taps itself; a tap on a key must not also inject
  // Confirm (X4 Pro tap-anywhere-is-Confirm).
  bool consumesTouchInput() const override { return true; }
  // Every key is already a tap target, Ok included, and a held key types its
  // alternative character just like a held Confirm — so the action bar's
  // Confirm slot is only a second way to press the highlighted key. Drop it and
  // let Back take the full width.
  //
  // The default (handlesDirectTouch(), false here) is wrong for this screen:
  // the keyboard hit-tests through consumesTouchInput() instead, so it opts out
  // of BOTH Confirm injections rather than just the tap one, and never picks up
  // the "my drawn UI is the Confirm" default that the list screens get for free.
  bool tapActivatesConfirm() const override { return true; }

 private:
  std::string title;
  std::string text;
  size_t maxLength;
  InputType inputType;
  bool passwordVisible = false;

  ButtonNavigator buttonNavigator;

  // Letters is the opening layer; "123" reaches the two symbol pages, and
  // Snippets is the URL fields' panel of ready-made address parts.
  enum class Layer : uint8_t { Letters, Symbols, MoreSymbols, Snippets };
  // Once drops back to Off after one character; a second press of Shift locks it.
  enum class ShiftState : uint8_t { Off, Once, Locked };

  int selectedRow = 0;
  int selectedCol = 0;
  Layer layer = Layer::Letters;
  ShiftState shiftState = ShiftState::Off;
  // False only on a touch board nobody has touched yet: there is no button
  // focus to show until a key is pressed or a swipe moves it.
  bool selectionVisible = true;
  bool confirmHeld = false;
  bool confirmLongHandled = false;

  bool cursorMode = false;
  bool togglePos = false;
  size_t cursorPos = 0;
  bool upHeld = false;
  bool upLongHandled = false;
  bool downHeld = false;
  bool downLongHandled = false;
  bool rightHeld = false;
  bool rightLongHandled = false;
  size_t savedCursorPos = 0;
  size_t rightStartCursorPos = 0;

  static constexpr int URL_SNIPPET_COLS = 3;
  static constexpr int URL_SNIPPET_COUNT = 9;
  static constexpr const char* const urlSnippets[URL_SNIPPET_COUNT] = {
      "https://", "www.", ".com", "http://", "192.168.", ".org", "/opds", ":8080", ".net"};

  int delPressCount = 0;
  bool hintVisible = false;
  unsigned long hintShowTime = 0;

  void onComplete(std::string text);
  void onCancel();

  static constexpr uint16_t LONG_PRESS_MS = 500;
  static constexpr uint16_t DEL_LONG_PRESS_MS = 1500;

  // Every row divides the panel into this many units, which fits ten letter
  // keys (6), the half-key indent of a nine-key row (3) and three snippets (20).
  static constexpr int ROW_UNITS = 60;
  static constexpr int CHAR_UNITS = 6;
  static constexpr int EDGE_KEY_UNITS = 9;  // Shift and Del, either side of the last character row

  struct Key {
    KeyboardKeyType type = KeyboardKeyType::Normal;
    char ch = '\0';               // the character a Normal key types
    const char* label = nullptr;  // text of a key that is not a single character
    uint8_t units = CHAR_UNITS;
  };

  // The panel as drawn. Touch hit-testing resolves against the same
  // rectangles, so there is no second copy of the layout arithmetic.
  struct KeyGrid {
    Rect panel;
    int keyHeight;
    int rows;
  };

  KeyGrid computeKeyGrid() const;
  int rowCount() const;
  int keyCount(int row) const;
  Key keyAt(int row, int col) const;
  Rect keyRect(const KeyGrid& grid, int row, int col) const;
  // Number keys above the letters. Touch boards reach digits through "123" and
  // get bigger keys for it; with buttons every extra layer costs several presses.
  bool hasNumberRow() const;
  // Touch: Done sits beside Back in the bottom bar. Themes and modes without a
  // bar keep it on the keyboard.
  bool doneInBar() const;
  // The characters of a row, without its Shift/Del or any bottom-row key.
  const char* rowChars(int row) const;
  bool isBottomRow(const int row) const { return row == rowCount() - 1; }
  void setLayer(Layer next);
  void moveRow(int delta);
  void moveCol(int delta);
  void drawKeys(const KeyGrid& grid) const;

#if FREEINK_CAP_TOUCH
  // Keys fire on touch-down (the panel's ~630 ms refresh is the floor, so the
  // finger's dwell on the glass was pure added latency). The contact's lift
  // still reports a tap, which must then be ignored: this marks that contact.
  bool touchDownFired = false;
  // Character the down press typed, which holding the key may swap for an
  // accent or its other case. '\0' when it typed none.
  char touchDownChar = '\0';
  // Done was pressed while another finger was down, so no tap will follow: it
  // runs once the glass is clear.
  bool donePending = false;

  // The accented forms offered above the panel after a letter is held (UTF-8,
  // one character per key), or nullptr. Points into a flash table. Picking one
  // replaces the letter the hold typed.
  const char* accents = nullptr;

  Rect accentRect(const KeyGrid& grid, int index, int count) const;
  void drawAccents(const KeyGrid& grid) const;
  // Types the accent at (lx, ly) if the row is open there.
  bool pressAccentAt(int lx, int ly);

  // Logical-frame tap point -> key cell. False when the point misses the panel.
  bool hitTestKey(int lx, int ly, int& row, int& col) const;
  // The same, but a touch between letters goes to the one the text makes likely.
  bool likelyKey(int lx, int ly, int& row, int& col) const;

  // Dispatches screen taps and long presses onto keys. Returns false when the
  // activity finished (Done pressed) and loop() must not touch state again.
  bool handleTouchInput();

  // Presses the key at (row, col) as a touch: selects it and runs it. Returns
  // false when that finished the activity (Done).
  bool pressTouchedKey(int row, int col);
#endif

  // What holding a character key types instead, or '\0'.
  char alternativeFor(char c) const;
  bool handleKeyPress();
  // False when the text is already at maxLength.
  bool insertText(const char* str, size_t length);
  bool insertChar(const char c) { return insertText(&c, 1); }
  void eraseBeforeCursor();
  // Byte offsets of the neighbouring characters, never inside a UTF-8 sequence.
  size_t previousCharStart(size_t pos) const;
  size_t nextCharStart(size_t pos) const;
};
