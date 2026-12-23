#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "lib/BookFusionSync/BookFusionBookmarkListParser.h"

namespace {
int failures = 0;

void check(const bool ok, const char* what) {
  if (ok) return;
  ++failures;
  fprintf(stderr, "FAIL: %s\n", what);
}

struct Result {
  std::vector<BookFusionRemoteBookmark> items;
  bool ok = false;
};

// Fed in `chunk`-byte pieces, as the network delivers it.
Result parse(const std::string& json, const size_t chunk) {
  Result r;
  BookFusionBookmarkListParser parser(
      [](void* ctx, const BookFusionRemoteBookmark& b) { static_cast<Result*>(ctx)->items.push_back(b); }, &r);
  for (size_t i = 0; i < json.size(); i += chunk) {
    parser.feed(json.data() + i, std::min(chunk, json.size() - i));
  }
  r.ok = parser.ok();
  return r;
}

bool near(const float a, const float b) { return std::fabs(a - b) < 1e-5f; }
}  // namespace

int main() {
  const std::string entries =
      R"([{"id":7,"title":"Café","chapter_index":3,"page_position_in_chapter":0.25,"page_position_in_book":0.325,)"
      R"("book":{"id":99,"title":"Not this"},"tags":["a",{"id":98}]},)"
      R"({"id":"8","title":null,"chapter_index":0,"page_position_in_chapter":0,"page_position_in_book":0}])";
  for (const size_t chunk : {size_t{1}, size_t{7}, size_t{4096}}) {
    for (const bool wrapped : {false, true}) {
      const Result r = parse(wrapped ? "{\"bookmarks\":" + entries + ",\"other\":[{\"id\":5}]}" : entries, chunk);
      check(r.ok, "complete list is ok");
      check(r.items.size() == 2, "two entries");
      if (r.items.size() != 2) continue;
      check(r.items[0].id == 7, "nested ids don't overwrite the entry's");
      check(strcmp(r.items[0].title, "Caf\xC3\xA9") == 0, "title, not the nested one");
      check(r.items[0].chapterIndex == 3, "chapter");
      check(near(r.items[0].pagePositionInChapter, 0.25f), "position in chapter");
      check(near(r.items[0].pagePositionInBook, 0.325f), "position in book");
      check(r.items[1].id == 8, "string id");
      check(r.items[1].title[0] == '\0', "null title; nothing left from the entry before");
      check(near(r.items[1].pagePositionInChapter, 0.0f), "zero is a position");
    }
  }

  // The web reader's own bookmarks, as the server returned them (66 spine items).
  const Result web = parse(R"json([{"id":4034576,"title":"Chapter 2","page":null,"chapter_index":8,
    "page_position_in_chapter":null,"page_position_in_book":0.13257575757575757,
    "cfi":"epubcfi(/6/18[part0008.xhtml]!/4/76/1:109)","created_at":"2026-12-20T12:14:00.000Z"
},
    {"id":4034577,"title":"Chapter 3","page":null,"chapter_index":9,
    "page_position_in_chapter":null,"page_position_in_book":0.13636363636363635,
    "cfi":"epubcfi(/6/20[part0009.xhtml]!/4/2/1)","created_at":"2026-12-20T12:14:03.000Z"},
    {"id":4034581,"title":"Chapter 3","page":null,"chapter_index":9,
    "page_position_in_chapter":null,"page_position_in_book":0.13920454545454547,
    "cfi":"epubcfi(/6/20[part0009.xhtml]!/4/16/1:154)","created_at":"2026-12-20T12:28:44.000Z"},
    {"id":4034582,"title":"Chapter 3","page":null,"chapter_index":9,
    "page_position_in_chapter":null,"page_position_in_book":0.14204545454545456,
    "cfi":"epubcfi(/6/20[part0009.xhtml]!/4/40/1:33)","created_at":"2026-12-20T12:28:46.000Z"}])json",
                           16);
  check(web.ok && web.items.size() == 4, "web reader list");
  if (web.items.size() == 4) {
    const uint32_t ids[] = {4034576, 4034577, 4034581, 4034582};
    const int chapters[] = {8, 9, 9, 9};
    const float positions[] = {0.75f, 0.0f, 0.1875f, 0.375f};
    for (int i = 0; i < 4; ++i) {
      float position = -1.0f;
      check(web.items[i].id == ids[i], "web reader id");
      check(web.items[i].chapterPosition(66, position) == chapters[i], "web reader chapter");
      check(position >= 0.0f && near(position, positions[i]), "web reader position in chapter");
    }
    check(strcmp(web.items[0].title, "Chapter 2") == 0, "web reader title");
  }
  // A chapter start must never be dropped or go negative, whatever the spine count.
  for (int spine = 1; spine <= 400; ++spine) {
    for (int c = 0; c < spine; ++c) {
      BookFusionRemoteBookmark b;
      b.chapterIndex = c;
      b.pagePositionInBook = static_cast<float>(static_cast<double>(c) / spine);
      float position = -1.0f;
      check(b.chapterPosition(spine, position) == c && position >= 0.0f && position < 1e-3f, "chapter start");
    }
  }

  const Result empty = parse("[]", 16);
  check(empty.ok && empty.items.empty(), "empty list");
  check(!parse("", 16).ok, "empty body is not ok");
  check(!parse(entries.substr(0, entries.size() - 20), 16).ok, "truncated body is not ok");
  check(!parse("{\"error\":\"nope\"}", 16).ok, "object without a list is not ok");

  const Result missing = parse(R"([{"id":9}])", 16);
  check(missing.items.size() == 1 && missing.items[0].chapterIndex < 0 && missing.items[0].pagePositionInChapter < 0 &&
            missing.items[0].pagePositionInBook < 0,
        "missing positions stay negative");
  float unused = 0.0f;
  check(!missing.items.empty() && missing.items[0].chapterPosition(10, unused) == -1, "no position, no chapter");

  // 63 ASCII bytes then a two-byte character: it straddles the 64-byte cap.
  const Result longTitle = parse("[{\"id\":1,\"title\":\"" + std::string(63, 'x') + "\xC3\xA9tail\"}]", 16);
  check(longTitle.items.size() == 1 && strlen(longTitle.items[0].title) == 63, "title cut on a UTF-8 boundary");
  const Result hugeTitle = parse("[{\"id\":1,\"title\":\"" + std::string(900, 'x') + "\"}]", 16);
  check(hugeTitle.ok && hugeTitle.items.size() == 1 && strlen(hugeTitle.items[0].title) == 64, "huge title is cut");

  if (failures == 0) printf("BookFusion bookmark list: all passed\n");
  return failures == 0 ? 0 : 1;
}
