#pragma once
#include <M5Unified.h>
#include <string>
#include "nowplaying.h"

class SonosUI {
public:
    SonosUI() = default;

    // Call once after M5.begin()
    void begin();

    // Reset diff state so the next render() forces a full repaint.
    // Call after waking from display sleep.
    void invalidate();

    // Re-renders track area only if np changed; always refreshes the status bar.
    void render(const NowPlaying& np);

    // Refreshes only the top status strip (time + battery). Call ~1×/sec from loop().
    void drawStatusBar();

    // Shows a full-screen status message (WiFi connecting, error, etc.)
    void showStatus(const char* msg);

private:
    NowPlaying _last;
    bool       _initialised  = false;
    int        _lastClockMin  = -1;
    int32_t    _lastBatPct    = -2; // -2 = never drawn
    int        _lastBatMode   = -1;
    float      _batPct        = -1; // smoothed percent, -1 = none yet
    int        _batMode       = -1;
    int        _lastFillW     = -1; // -1 = never drawn

    void drawScreen(const NowPlaying& np);
    int  readBatteryPercent(int& mode); // 0 battery, 1 charging, 2 plugged in and full; -1 on error
    void drawProgressBar(const NowPlaying& np);
    void drawStateIcon(TransportState state, int x, int y, int size);

    // Wraps text into at most maxLines lines of maxWidth pixels each.
    // UTF-8 aware; measures with textWidth(). Returns the number of lines
    // written; advances cursorY.
    int drawWrapped(const std::string& text, int x, int& cursorY,
                    int maxWidth, int maxLines, const lgfx::IFont* font);
};
