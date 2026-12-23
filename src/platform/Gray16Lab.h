#pragma once

// Dev-only (X4 Pro builds with ENABLE_SERIAL_LOG): a waveform bench for 16-level
// text. The Mac sends the UC8179's tables, the codes each pixel takes and the test
// page over serial (scripts/gray16_lab.py), the panel runs them, and a camera
// measures the result, so a new recipe needs no new firmware.

#if FREEINK_DEVICE_X4PRO && defined(ENABLE_SERIAL_LOG) && !defined(SIMULATOR)
#define CROSSPOINT_GRAY16_LAB 1
namespace gray16lab {
// Holds the panel and reads commands until `EXIT`, a button, or 30 idle minutes.
void run();
}  // namespace gray16lab
#else
#define CROSSPOINT_GRAY16_LAB 0
#endif
