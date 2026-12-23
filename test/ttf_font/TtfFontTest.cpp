// TtfEpdFont over the SDK's FreeType, on the host: the real class, real font files.
#include <Logging.h>
#include <TtfEpdFont.h>
#include <esp_heap_caps.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      ++failures;                      \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
    }                                  \
  } while (0)

using Style = EpdFontFamily::Style;
constexpr Style STYLES[] = {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::ITALIC,
                            EpdFontFamily::BOLD_ITALIC};

TtfEpdFont* load(const std::vector<std::string>& files, const uint8_t pt) {
  TtfEpdFont* font = TtfEpdFont::create();
  for (size_t i = 0; i < files.size(); ++i) {
    if (!files[i].empty())
      CHECK(font->addSource(static_cast<uint8_t>(i), files[i].c_str()) == TtfEpdFont::LoadResult::OK, "%s",
            files[i].c_str());
  }
  CHECK(font->load(pt) == TtfEpdFont::LoadResult::OK, "load %u pt", pt);
  return font;
}

// Total coverage of a glyph, 0..3 per pixel.
long inkOf(const EpdFontFamily& family, const uint32_t cp, const Style style) {
  const EpdGlyph* g = family.getGlyph(cp, style);
  if (!g) return -1;
  const uint8_t* bits = family.getData(style)->bitmap + g->dataOffset;
  long ink = 0;
  for (int i = 0; i < g->width * g->height; ++i) ink += (bits[i >> 2] >> ((3 - (i & 3)) * 2)) & 3;
  return ink;
}

void checkFamily(const char* name, const std::vector<std::string>& files) {
  std::printf("%s\n", name);
  const int before = hostLiveBlocks;
  for (const uint8_t pt : {6, 8, 10, 12}) {
    TtfEpdFont* font = load(files, pt);
    const EpdFontFamily family = font->family();
    for (const Style style : STYLES) {
      const EpdFontData* data = family.getData(style);
      CHECK(data->advanceY > data->ascender && data->descender < 0, "%u pt line %d asc %d desc %d", pt, data->advanceY,
            data->ascender, data->descender);
      for (uint32_t cp = 0x20; cp < 0x180; ++cp) {
        const EpdGlyph* g = family.getGlyph(cp, style);
        CHECK(g != nullptr, "U+%04X style %d", static_cast<unsigned>(cp), style);
        if (cp > 0x20 && cp < 0x7F) CHECK(g && g->width && g->advanceX, "U+%04X empty", static_cast<unsigned>(cp));
      }
      CHECK(family.getGlyph(' ', style)->width == 0 && family.getGlyph(' ', style)->advanceX > 0, "space");
      // Light hinting puts every flat-bottomed letter on the baseline: top == height.
      for (const char c : {'H', 'n', 'x'}) {
        const EpdGlyph* g = family.getGlyph(static_cast<uint8_t>(c), style);
        if (style == EpdFontFamily::REGULAR)
          CHECK(g->top == g->height, "%u pt '%c' top %d height %d", pt, c, g->top, g->height);
      }
    }
    CHECK(inkOf(family, 'H', EpdFontFamily::BOLD) > inkOf(family, 'H', EpdFontFamily::REGULAR), "bold not heavier");
    TtfEpdFont::destroy(font);
  }
  static int library = -1;  // FreeType's shared library object stays, by design
  if (library < 0)
    library = hostLiveBlocks - before;
  else
    CHECK(hostLiveBlocks == before, "%d blocks leaked", hostLiveBlocks - before);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const std::string fonts = argv[1], tmp = argv[2];
  const std::string bk = fonts + "/Bookerly/Bookerly-", od = fonts + "/OpenDyslexic/OpenDyslexic-";
  checkFamily("Bookerly, four files", {bk + "Regular.ttf", bk + "Bold.ttf", bk + "Italic.ttf", bk + "BoldItalic.ttf"});
  checkFamily("Bookerly, regular only", {bk + "Regular.ttf"});
  checkFamily("OpenDyslexic (.otf)", {od + "Regular.otf", od + "Bold.otf", od + "Italic.otf", od + "BoldItalic.otf"});
  checkFamily("Noto Sans, no bold italic",
              {fonts + "/NotoSans/NotoSans-Regular.ttf", fonts + "/NotoSans/NotoSans-Bold.ttf"});

  {  // Kerning reaches the caller, and 8-bit glyphs keep the same metrics as 2-bit ones.
    TtfEpdFont* font = load({bk + "Regular.ttf"}, 12);
    const EpdFontFamily family = font->family();
    CHECK(family.getKerning('A', 'V') < 0, "AV kern %d", family.getKerning('A', 'V'));
    CHECK(family.getKerning('n', 'n') == 0, "nn kern %d", family.getKerning('n', 'n'));
    const EpdGlyph two = *family.getGlyph('g');
    TtfEpdFont::setGray16Glyphs(true);
    const EpdGlyph eight = *family.getGlyph('g');
    CHECK(two.width == eight.width && two.height == eight.height && two.left == eight.left && two.top == eight.top &&
              two.advanceX == eight.advanceX,
          "8-bit metrics differ");
    TtfEpdFont::setGray16Glyphs(false);
    // Over the glyph table's capacity: it flushes and keeps answering.
    for (uint32_t cp = 0x20; cp < 0x3000; ++cp) family.getGlyph(cp);
    CHECK(family.getGlyph('a') != nullptr, "after flushes");
    TtfEpdFont::destroy(font);
  }

  // Damaged files: refused, or drawn wrong, but never a bad memory access (ASan).
  hostLogQuiet = true;
  std::vector<uint8_t> good;
  for (const std::string& path : {bk + "Regular.ttf", od + "Regular.otf"}) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    std::fseek(f, 0, SEEK_END);
    good.resize(static_cast<size_t>(std::ftell(f)));
    std::rewind(f);
    CHECK(std::fread(good.data(), 1, good.size(), f) == good.size(), "read");
    std::fclose(f);
    uint32_t seed = 1;
    const auto next = [&seed] { return seed = seed * 1664525u + 1013904223u; };
    const std::string bad = tmp + "/bad.font";
    int refused = 0;
    for (int round = 0; round < 60; ++round) {
      std::vector<uint8_t> bytes = good;
      if (round < 10)
        bytes.resize(good.size() * static_cast<size_t>(round) / 10 + 1);
      else
        for (int i = 0; i < 40; ++i) bytes[(next() >> 4) % bytes.size()] = static_cast<uint8_t>(next() >> 16);
      f = std::fopen(bad.c_str(), "wb");
      std::fwrite(bytes.data(), 1, bytes.size(), f);
      std::fclose(f);
      TtfEpdFont* font = TtfEpdFont::create();
      if (font->addSource(0, bad.c_str()) != TtfEpdFont::LoadResult::OK ||
          font->load(8) != TtfEpdFont::LoadResult::OK) {
        ++refused;
      } else {
        CHECK(round >= 10, "truncated file accepted (round %d)", round);
        const EpdFontFamily family = font->family();
        for (const Style style : STYLES)
          for (uint32_t cp = 0x20; cp < 0x180; ++cp) family.getGlyph(cp, style), family.getKerning('A', cp, style);
      }
      TtfEpdFont::destroy(font);
    }
    std::printf("damaged copies of %s: %d of 60 refused\n", path.c_str() + fonts.size(), refused);
  }
  std::printf(failures ? "%d failure(s)\n" : "ttf_font: all passed\n", failures);
  return failures ? 1 : 0;
}
