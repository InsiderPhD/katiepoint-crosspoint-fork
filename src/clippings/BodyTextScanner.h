#pragma once

#include <Print.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

// Streaming walk over a chapter's raw XHTML, shared by HighlightOffsetFinder and
// BookSearch. Fed byte by byte through Epub::readItemContentsToStream, it never
// holds the chapter: the whole state below is ~40 bytes.
namespace BodyText {

inline size_t encodeUtf8(const uint32_t cp, uint8_t* out) {
  if (cp < 0x80) {
    out[0] = static_cast<uint8_t>(cp);
    return 1;
  }
  if (cp < 0x800) {
    out[0] = static_cast<uint8_t>(0xC0 | (cp >> 6));
    out[1] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = static_cast<uint8_t>(0xE0 | (cp >> 12));
    out[1] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
    out[2] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = static_cast<uint8_t>(0xF0 | (cp >> 18));
  out[1] = static_cast<uint8_t>(0x80 | ((cp >> 12) & 0x3F));
  out[2] = static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F));
  out[3] = static_cast<uint8_t>(0x80 | (cp & 0x3F));
  return 4;
}

// Incremental UTF-8 decoder. A malformed byte decodes as U+FFFD so offsets
// keep advancing one unit per bad byte.
struct Utf8Decoder {
  uint32_t cp = 0;
  uint8_t remaining = 0;

  // Returns true when `out` holds a complete code point.
  bool feed(const uint8_t b, uint32_t& out) {
    if (remaining > 0) {
      if ((b & 0xC0) == 0x80) {
        cp = (cp << 6) | (b & 0x3F);
        if (--remaining == 0) {
          out = cp;
          return true;
        }
        return false;
      }
      remaining = 0;  // truncated sequence; fall through and treat b as a lead byte
    }
    if (b < 0x80) {
      out = b;
      return true;
    }
    if ((b & 0xE0) == 0xC0) {
      cp = b & 0x1F;
      remaining = 1;
    } else if ((b & 0xF0) == 0xE0) {
      cp = b & 0x0F;
      remaining = 2;
    } else if ((b & 0xF8) == 0xF0) {
      cp = b & 0x07;
      remaining = 3;
    } else {
      out = 0xFFFD;
      return true;
    }
    return false;
  }
};

struct NamedEntity {
  const char* name;
  uint32_t cp;
};
inline constexpr NamedEntity NAMED_ENTITIES[] = {
    {"amp", '&'},      {"lt", '<'},       {"gt", '>'},       {"quot", '"'},      {"apos", '\''},
    {"nbsp", 0x00A0},  {"shy", 0x00AD},   {"ndash", 0x2013}, {"mdash", 0x2014},  {"lsquo", 0x2018},
    {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"hellip", 0x2026}, {"copy", 0x00A9},
};

// Print sink fed the raw chapter XHTML by Epub::readItemContentsToStream.
// Walks the <body> text content (entities decoded, CRLF normalised the way XML
// does) and hands each code point to onText(), flagging whether CrossPoint's page
// parser would count it (text inside head/style/script/title/rp is not visible).
class Scanner : public Print {
 public:
  size_t write(const uint8_t b) override {
    consume(b);
    ++rawByte;
    return 1;
  }

  size_t write(const uint8_t* buffer, const size_t size) override {
    for (size_t i = 0; i < size; ++i) write(buffer[i]);
    return size;
  }

 protected:
  virtual void onText(uint32_t cp, bool visible) = 0;
  // Stop consuming: the rest of the chapter is irrelevant.
  void stop() { mode = Mode::Done; }
  bool stopped() const { return mode == Mode::Done; }
  size_t rawBytesSeen() const { return rawByte; }
  // Back to the start-of-document state, so one scanner can walk several chapters.
  void resetScanner() {
    mode = Mode::Text;
    inBody = false;
    nonVisibleDepth = 0;
    lastTagChar = 0;
    decoder = Utf8Decoder{};
    tagLen = 0;
    tagNameDone = false;
    tagQuote = 0;
    dashes = 0;
    entityLen = 0;
    rawByte = 0;
    prevCr = false;
  }

 private:
  enum class Mode : uint8_t { Text, Tag, Comment, Entity, Done };

  void consume(const uint8_t c) {
    switch (mode) {
      case Mode::Done:
        return;
      case Mode::Tag:
        consumeTag(c);
        return;
      case Mode::Comment:
        // "-->" closes; count consecutive dashes before '>'.
        if (c == '>' && dashes >= 2) {
          mode = Mode::Text;
        }
        dashes = (c == '-') ? static_cast<uint8_t>(dashes + 1) : 0;
        return;
      case Mode::Entity:
        consumeEntity(c);
        return;
      case Mode::Text:
        if (c == '<') {
          beginTag();
        } else if (!inBody) {
          // <head> content isn't part of body text.
        } else if (c == '&') {
          mode = Mode::Entity;
          entityLen = 0;
        } else {
          uint32_t cp;
          if (decoder.feed(c, cp)) emit(cp);
        }
        return;
    }
  }

  void beginTag() {
    mode = Mode::Tag;
    lastTagChar = 0;
    tagLen = 0;
    tagNameDone = false;
    tagQuote = 0;
  }

  void consumeTag(const uint8_t c) {
    if (tagQuote != 0) {
      if (c == tagQuote) tagQuote = 0;
      return;
    }
    if (!tagNameDone) {
      const bool nameChar = c != '>' && c != ' ' && c != '\t' && c != '\n' && c != '\r' && !(c == '/' && tagLen > 0);
      if (nameChar) {
        if (tagLen < sizeof(tagName)) tagName[tagLen] = static_cast<char>(c | 0x20);  // ASCII lower-case
        ++tagLen;
        if (tagLen == 3 && memcmp(tagName, "!--", 3) == 0) {
          mode = Mode::Comment;
          dashes = 0;
        }
        return;
      }
      tagNameDone = true;
    }
    if (c == '"' || c == '\'') {
      tagQuote = c;
    } else if (c == '>') {
      mode = Mode::Text;
      if (tagLen == 4 && memcmp(tagName, "body", 4) == 0) {
        inBody = true;
      } else if (tagLen == 5 && memcmp(tagName, "/body", 5) == 0) {
        mode = Mode::Done;
      } else if (inBody) {
        // CrossPoint's page parser does not count text inside these.
        const bool closing = tagLen > 0 && tagName[0] == '/';
        if (isNonVisibleTag(closing ? tagName + 1 : tagName, closing ? tagLen - 1 : tagLen)) {
          if (closing) {
            if (nonVisibleDepth > 0) --nonVisibleDepth;
          } else if (lastTagChar != '/') {
            ++nonVisibleDepth;
          }
        }
      }
    }
    lastTagChar = c;
  }

  static bool isNonVisibleTag(const char* name, const size_t len) {
    // tagName holds at most 8 lower-cased bytes; longer names never match.
    const auto is = [&](const char* tag) { return len == strlen(tag) && memcmp(name, tag, len) == 0; };
    return is("head") || is("style") || is("script") || is("title") || is("rp");
  }

  void consumeEntity(const uint8_t c) {
    if (c == ';') {
      mode = Mode::Text;
      emit(decodeEntity());
      return;
    }
    if (entityLen < sizeof(entity) && c != '<' && c != '&' && c != ' ' && c != '\n') {
      entity[entityLen++] = static_cast<char>(c);
      return;
    }
    // Not an entity after all: the '&' and what followed are literal text.
    mode = Mode::Text;
    emit('&');
    for (uint8_t i = 0; i < entityLen; ++i) emit(static_cast<uint8_t>(entity[i]));
    consume(c);
  }

  uint32_t decodeEntity() const {
    char name[sizeof(entity) + 1];
    memcpy(name, entity, entityLen);
    name[entityLen] = '\0';
    if (name[0] == '#') {
      const bool hex = name[1] == 'x' || name[1] == 'X';
      const unsigned long v = strtoul(name + (hex ? 2 : 1), nullptr, hex ? 16 : 10);
      return (v == 0 || v > 0x10FFFF) ? 0xFFFD : static_cast<uint32_t>(v);
    }
    for (const auto& e : NAMED_ENTITIES) {
      if (strcmp(e.name, name) == 0) return e.cp;
    }
    return 0xFFFD;
  }

  void emit(uint32_t cp) {
    // XML normalises CRLF and a lone CR to one LF.
    const bool afterCr = prevCr;
    prevCr = cp == '\r';
    if (cp == '\r') {
      cp = '\n';
    } else if (cp == '\n' && afterCr) {
      return;
    }
    onText(cp, nonVisibleDepth == 0);
  }

  Mode mode = Mode::Text;
  bool inBody = false;
  uint8_t nonVisibleDepth = 0;
  uint8_t lastTagChar = 0;  // previous byte inside the current tag, to spot "/>"

  Utf8Decoder decoder;
  char tagName[8] = {};
  size_t tagLen = 0;
  bool tagNameDone = false;
  uint8_t tagQuote = 0;
  uint8_t dashes = 0;
  char entity[10] = {};
  uint8_t entityLen = 0;

  size_t rawByte = 0;
  bool prevCr = false;
};

}  // namespace BodyText
