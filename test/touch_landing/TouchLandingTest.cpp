#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "lib/hal/TouchLandingTracker.h"

namespace {
using Contact = TouchLandingTracker::Contact;
int failures = 0;

void expect(const char* what, const std::string& actual, const std::string& expected) {
  if (actual == expected) return;
  std::printf("FAIL %s: got '%s', expected '%s'\n", what, actual.c_str(), expected.c_str());
  ++failures;
}

// Spells the landings as "x" (the SDK's) or "x+" (overlapping).
struct Glass {
  TouchLandingTracker tracker;
  std::string landed;

  Glass& poll(std::initializer_list<Contact> down, const bool pressed = false, const uint32_t hidden = 0) {
    const std::vector<Contact> list(down);
    TouchLandingTracker::Landing landing{};
    if (tracker.update(list.data(), static_cast<uint8_t>(list.size()), hidden, pressed, landing)) {
      landed += std::to_string(landing.x) + (landing.overlapping ? "+ " : " ");
    }
    return *this;
  }
  Glass& hold(std::initializer_list<Contact> down, const int polls = 6) {
    for (int i = 0; i < polls; ++i) poll(down);
    return *this;
  }
};
}  // namespace

int main() {
  {
    Glass g;
    g.poll({{0, 100, 5}}, true);
    expect("lands at once", g.landed, "100 ");
    g.hold({{0, 150, 5}}).hold({});
    expect("once only", g.landed, "100 ");
  }
  {
    // Alternating thumbs that never leave the glass empty.
    Glass g;
    g.poll({{0, 1, 5}}, true).hold({{0, 1, 5}}).hold({{0, 1, 5}, {1, 2, 5}}).hold({{1, 2, 5}});
    g.hold({{0, 3, 5}, {1, 2, 5}}).hold({{0, 3, 5}}).hold({{0, 3, 5}, {1, 4, 5}}).hold({});
    expect("overlapping thumbs", g.landed, "1 2+ 3+ 4+ ");
  }
  {
    Glass g;
    g.poll({{0, 1, 5}}, true).poll({{0, 1, 5}, {1, 2, 5}}).hold({});
    expect("quick pair, in order", g.landed, "1 2+ ");
  }
  {
    Glass g;
    g.hold({{4, 7, 5}, {5, 8, 5}}).hold({});
    expect("two land in one poll", g.landed, "7+ 8+ ");
  }
  {
    Glass g;
    g.poll({{0, 1, 5}}, true).poll({{1, 2, 5}}).hold({{1, 2, 5}}).hold({});
    expect("lift and landing share a report", g.landed, "1 2+ ");
  }
  {
    Glass g;
    g.poll({{0, 1, 5}}, true).poll({{0, 9, 5}}, true).hold({{0, 9, 5}}).hold({});
    expect("missed lift, same id", g.landed, "1 9 ");
  }
  {
    // Q held at the edge, I pressed on the same row: the driver hides Q.
    Glass g;
    g.poll({{2, 1, 5}}, true).hold({{2, 1, 5}});
    for (int i = 0; i < 6; ++i) g.poll({{3, 2, 5}}, false, 1UL << 2);
    g.hold({{2, 1, 5}}).hold({});
    expect("hidden finger returns", g.landed, "1 2+ ");
  }
  {
    Glass g;
    g.poll({{3, 2, 5}}, true, 1UL << 4).hold({{4, 1, 5}}).hold({});
    expect("ghost outlives the finger", g.landed, "2 ");
  }
  if (failures == 0) std::puts("touch landing: all passed");
  return failures == 0 ? 0 : 1;
}
