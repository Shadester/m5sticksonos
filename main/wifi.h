#pragma once
#include <cstdint>

// WiFi station that connects in the background and reconnects on its own.
namespace wifi {

using ChangeCb = void (*)(bool up); // called from the event-loop task

void     start(ChangeCb cb);           // init + connect; returns at once
bool     waitUp(uint32_t timeoutMs);   // block until an IP is obtained
bool     isUp();
void     setPowerSave(bool saving);    // true: radio sleeps between beacons (slow replies); false: responsive
uint32_t downForMs();                  // 0 while up, else time since it went down

} // namespace wifi
