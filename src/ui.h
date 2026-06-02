#pragma once
#include <M5Unified.h>
#include "sonos.h"

class SonosUI {
public:
    SonosUI() = default;

    // Call once after M5.begin()
    void begin();

    // Re-renders the screen only if np differs from the last drawn state.
    void render(const NowPlaying& np);

    // Shows a full-screen status message (WiFi connecting, error, etc.)
    void showStatus(const String& msg);

private:
    NowPlaying _last;
    bool       _initialised = false;

    void drawScreen(const NowPlaying& np);
    void drawStateIcon(TransportState state, int x, int y, int size);

    // Wraps text into at most maxLines lines of maxWidth pixels each.
    // Returns the number of lines written; advances cursorY.
    int drawWrapped(const String& text, int x, int& cursorY,
                    int maxWidth, int maxLines, uint8_t textSize);
};
