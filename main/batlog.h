#pragma once
#include <stdint.h>

// ---------------------------------------------------------------------------
// BatLog — NVS-persisted battery drain logger
//
// Samples voltage, current, %, and timestamp at each state transition and
// stores them in a 48-entry circular buffer in NVS flash.  The buffer
// survives a full PM1 hardware power-off (RTC memory does not).
//
// Usage:
//   BatLog::begin()          once in setup(), loads NVS into RAM
//   BatLog::record(ev)       at each transition (BOOT, DISPLAY_SLEEP, …)
//   BatLog::dump()           prints full history to Serial; any serial byte
//                             in loop() triggers this on demand
//   BatLog::clear()          wipe all history (BtnB held at boot)
// ---------------------------------------------------------------------------

namespace BatLog {

enum Event : uint8_t {
    BOOT          = 0,
    DISPLAY_SLEEP = 1,
    POWER_OFF     = 2,
    WAKE          = 3,
    DEEP_SLEEP    = 4,
    BAD_RESET     = 5, // abnormal reset (crash, watchdog, brownout); `extra` = esp_reset_reason_t
};

void begin();            // load NVS buffer into RAM
void record(Event ev, uint8_t extra = 0); // sample battery + clock, append entry, persist
void dump();             // print history oldest→newest to Serial
void clear();            // wipe all history from NVS

} // namespace BatLog
