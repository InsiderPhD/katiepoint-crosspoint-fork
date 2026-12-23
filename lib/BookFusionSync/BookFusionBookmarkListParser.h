#pragma once

#include <StreamingJsonParser.h>
#include <Utf8.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "BookFusionSyncClient.h"

/**
 * Parses BookFusion's bookmark list one entry at a time, so the response body
 * never sits in the heap. The list is the root array, or the first array inside
 * a wrapper object; an entry is an object opened directly in it. Nested objects
 * inside an entry are skipped. Holds the JSON token buffer (~600 bytes), so
 * allocate it on the heap, not on a task stack.
 */
class BookFusionBookmarkListParser {
 public:
  using Callback = void (*)(void* ctx, const BookFusionRemoteBookmark& bookmark);

  BookFusionBookmarkListParser(Callback callback, void* ctx)
      : callback_(callback),
        ctx_(ctx),
        parser_(JsonCallbacks{this, sOnKey, sOnValue, sOnValue, sOnBool, sOnNull, sOnObjectStart, sOnObjectEnd,
                              sOnArrayStart, sOnArrayEnd, sOnValue}) {}
  // The JSON callbacks hold `this`.
  BookFusionBookmarkListParser(const BookFusionBookmarkListParser&) = delete;
  BookFusionBookmarkListParser& operator=(const BookFusionBookmarkListParser&) = delete;

  void feed(const char* data, const size_t len) { parser_.feed(data, len); }

  int count() const { return count_; }
  // The whole list arrived and was well formed.
  bool ok() const { return listClosed_ && depth_ == 0 && !parser_.hasError(); }

 private:
  enum class Key : uint8_t { NONE, ID, TITLE, CHAPTER_INDEX, POSITION_IN_CHAPTER, POSITION_IN_BOOK };

  static BookFusionBookmarkListParser& self(void* ctx) { return *static_cast<BookFusionBookmarkListParser*>(ctx); }
  static void sOnKey(void* ctx, const char* key, size_t len) { self(ctx).onKey(key, len); }
  static void sOnValue(void* ctx, const char* value, size_t len) { self(ctx).onValue(value, len); }
  static void sOnBool(void* ctx, bool) { self(ctx).key_ = Key::NONE; }
  static void sOnNull(void* ctx) { self(ctx).key_ = Key::NONE; }
  static void sOnObjectStart(void* ctx) { self(ctx).onObjectStart(); }
  static void sOnObjectEnd(void* ctx) { self(ctx).onObjectEnd(); }
  static void sOnArrayStart(void* ctx) { self(ctx).onArrayStart(); }
  static void sOnArrayEnd(void* ctx) { self(ctx).onArrayEnd(); }

  static bool keyIs(const char* key, const size_t len, const char* expected) {
    return strlen(expected) == len && memcmp(key, expected, len) == 0;
  }

  void onKey(const char* key, const size_t len) {
    key_ = Key::NONE;
    if (entryDepth_ == 0 || depth_ != entryDepth_) return;
    if (keyIs(key, len, "id")) {
      key_ = Key::ID;
    } else if (keyIs(key, len, "title")) {
      key_ = Key::TITLE;
    } else if (keyIs(key, len, "chapter_index")) {
      key_ = Key::CHAPTER_INDEX;
    } else if (keyIs(key, len, "page_position_in_chapter")) {
      key_ = Key::POSITION_IN_CHAPTER;
    } else if (keyIs(key, len, "page_position_in_book")) {
      key_ = Key::POSITION_IN_BOOK;
    }
  }

  // Strings and numbers alike: the parser null-terminates every token.
  void onValue(const char* value, const size_t len) {
    switch (key_) {
      case Key::ID:
        current_.id = static_cast<uint32_t>(strtoul(value, nullptr, 10));
        break;
      case Key::TITLE: {
        const size_t n = len < sizeof(current_.title) - 1 ? len : sizeof(current_.title) - 1;
        memcpy(current_.title, value, n);
        current_.title[n] = '\0';
        current_.title[utf8SafeTruncateBuffer(current_.title, static_cast<int>(n))] = '\0';
        break;
      }
      case Key::CHAPTER_INDEX:
        current_.chapterIndex = atoi(value);
        break;
      case Key::POSITION_IN_CHAPTER:
        current_.pagePositionInChapter = strtof(value, nullptr);
        break;
      case Key::POSITION_IN_BOOK:
        current_.pagePositionInBook = strtof(value, nullptr);
        break;
      case Key::NONE:
        break;
    }
    key_ = Key::NONE;
  }

  void onObjectStart() {
    if (listDepth_ > 0 && !listClosed_ && depth_ == listDepth_) {
      entryDepth_ = depth_ + 1;
      current_ = BookFusionRemoteBookmark{};
    }
    ++depth_;
    key_ = Key::NONE;
  }

  void onObjectEnd() {
    if (entryDepth_ != 0 && depth_ == entryDepth_) {
      entryDepth_ = 0;
      ++count_;
      callback_(ctx_, current_);
    }
    if (depth_ > 0) --depth_;
    key_ = Key::NONE;
  }

  void onArrayStart() {
    if (listDepth_ == 0) listDepth_ = depth_ + 1;  // the first array is the list
    ++depth_;
    key_ = Key::NONE;
  }

  void onArrayEnd() {
    if (listDepth_ > 0 && depth_ == listDepth_) listClosed_ = true;
    if (depth_ > 0) --depth_;
    key_ = Key::NONE;
  }

  Callback callback_;
  void* ctx_;
  StreamingJsonParser parser_;
  BookFusionRemoteBookmark current_{};
  Key key_ = Key::NONE;
  int depth_ = 0;
  int listDepth_ = 0;   // 0 = list not seen yet
  int entryDepth_ = 0;  // 0 = not inside an entry
  bool listClosed_ = false;
  int count_ = 0;
};
