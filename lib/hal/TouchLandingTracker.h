#pragma once

#include <cstdint>

// Reports each finger that lands on the glass, once, for typing: the SDK's press
// edge misses one that lands while another is still down, as two thumbs do.
//
// Feed it every poll. Contacts are told apart by the controller's track ids, so
// a board whose ids are not stable across frames cannot use it.
class TouchLandingTracker {
 public:
  static constexpr uint8_t MAX_CONTACTS = 4;

  struct Contact {
    uint8_t id;
    uint16_t x;
    uint16_t y;
  };
  struct Landing {
    uint16_t x;
    uint16_t y;
    bool overlapping;  // not the SDK's press, so no tap will follow
  };

  // hidden: ids (bit per id) the driver took for ghosts. They never land, not
  // even if they surface later, and a finger that returns does not land again.
  // pressed: the SDK raised its own press edge this poll, for contact 0.
  // Returns true with one landing, oldest first; a second one waits for the next poll.
  bool update(const Contact* contacts, const uint8_t count, const uint32_t hidden, const bool pressed, Landing& out) {
    // The SDK restarts a contact whose lift it missed: same id, another touch.
    if (pressed && count > 0) known &= ~idBit(contacts[0].id);

    uint32_t down = 0;
    for (uint8_t i = 0; i < count; ++i) down |= idBit(contacts[i].id);
    known = (known & down) | hidden;  // a lifted finger's id may be reused

    for (uint8_t i = 0; i < count; ++i) {
      if ((known & idBit(contacts[i].id)) || pendingCount == MAX_CONTACTS) continue;
      known |= idBit(contacts[i].id);
      pending[pendingCount++] = {contacts[i].x, contacts[i].y, !(pressed && i == 0)};
    }

    if (pendingCount == 0) return false;
    out = pending[0];
    --pendingCount;
    for (uint8_t i = 0; i < pendingCount; ++i) pending[i] = pending[i + 1];
    return true;
  }

 private:
  // Track ids are 5-bit on the TMA525C and 4-bit on the GT911.
  static constexpr uint32_t idBit(const uint8_t id) { return 1UL << (id & 0x1F); }

  uint32_t known = 0;
  Landing pending[MAX_CONTACTS] = {};
  uint8_t pendingCount = 0;
};
