#include "ui.h"
#include <M5Unified.h>
#include <time.h>

// Colour palette
static const uint32_t BG_COLOR      = 0x1a1a2e; // deep navy
static const uint32_t TITLE_COLOR   = 0xffffff; // white
static const uint32_t ARTIST_COLOR  = 0x888888; // medium grey
static const uint32_t ALBUM_COLOR   = 0x555555; // dim grey
static const uint32_t PLAY_COLOR    = 0x00e676; // green
static const uint32_t PAUSE_COLOR   = 0xffa726; // amber
static const uint32_t STOP_COLOR    = 0x78909c; // steel blue-grey
static const uint32_t BAT_OK_COLOR  = 0x00e676; // green  (> 20 %)
static const uint32_t BAT_LOW_COLOR = 0xff5252; // red   (<= 20 %)
static const uint32_t BAR_COLOR     = 0x333355; // subtle separator

// Layout constants (240 × 135 landscape)
static const int STATUS_H   = 18; // status strip height (y 0..STATUS_H-1), size-2 text
static const int CONTENT_Y0 = STATUS_H + 2; // first pixel of content area
static const int ICON_CX    = 28; // icon column centre-x
static const int TEXT_X     = 56; // text column start-x

// ---------------------------------------------------------------------------
// Initialisation
// ---------------------------------------------------------------------------
void SonosUI::invalidate()
{
    _last         = NowPlaying{};
    _lastClockMin = -1;
    _lastBatPct   = -2;
}

void SonosUI::begin()
{
    M5.Display.setRotation(1);       // landscape, button on right
    M5.Display.setBrightness(40);    // dimmest usable; minimises display current
    M5.Display.fillScreen(BG_COLOR);
    _initialised = true;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void SonosUI::render(const NowPlaying& np)
{
    if (!_initialised) return;
    if (np != _last) {
        _last = np;
        drawScreen(np);
    }
    drawStatusBar(); // always refresh time/battery
}

void SonosUI::showStatus(const String& msg)
{
    if (!_initialised) return;
    M5.Display.fillScreen(BG_COLOR);
    M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
    M5.Display.setTextSize(2);
    M5.Display.setCursor(4, 60);
    M5.Display.print(msg);
    _last        = NowPlaying{};
    _lastClockMin = -1; // force status bar repaint after this
    _lastBatPct   = -2;
}

// ---------------------------------------------------------------------------
// Status strip: time (left) + battery (right)
// ---------------------------------------------------------------------------
void SonosUI::drawStatusBar()
{
    if (!_initialised) return;

    struct tm t;
    bool      timeSynced = getLocalTime(&t, 0);
    int       curMin     = timeSynced ? t.tm_hour * 60 + t.tm_min : -1;
    // Average 5 samples to reduce ADC noise (M5PM1 has no hardware fuel gauge)
    int32_t batSum = 0;
    for (int i = 0; i < 5; i++) batSum += M5.Power.getBatteryLevel();
    int32_t   batPct  = batSum / 5;
    bool      charging = M5.Power.isCharging();

    // Early exit when nothing meaningful changed.
    // Battery uses a 5% hysteresis to suppress ADC noise flicker.
    bool batChanged = (charging != _lastCharging) ||
                      (batPct < 0 && _lastBatPct >= 0) ||
                      (batPct >= 0 && abs(batPct - _lastBatPct) >= 5);
    if (curMin == _lastClockMin && !batChanged) return;
    _lastClockMin = curMin;
    _lastBatPct   = batPct;
    _lastCharging = charging;

    const int W = M5.Display.width(); // 240

    // Clear strip and draw separator
    M5.Display.fillRect(0, 0, W, STATUS_H, BG_COLOR);
    M5.Display.drawFastHLine(0, STATUS_H, W, BAR_COLOR);

    M5.Display.setTextSize(2);

    // --- Clock (left) ---
    M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
    M5.Display.setCursor(2, 1);
    if (timeSynced) {
        char buf[6];
        snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
        M5.Display.print(buf);
    } else {
        M5.Display.print("--:--");
    }

    // --- Battery (right) ---
    if (batPct >= 0) {
        char buf[8];
        if (charging) {
            snprintf(buf, sizeof(buf), "+%d%%", (int)batPct);
        } else {
            snprintf(buf, sizeof(buf), "%d%%", (int)batPct);
        }
        uint32_t col = (batPct <= 20) ? BAT_LOW_COLOR : BAT_OK_COLOR;
        M5.Display.setTextColor(col, BG_COLOR);
        int textW = strlen(buf) * 12; // size-2 chars are 12px wide
        M5.Display.setCursor(W - textW - 2, 1);
        M5.Display.print(buf);
    }
}

// ---------------------------------------------------------------------------
// Full screen repaint (called when track changes)
// ---------------------------------------------------------------------------

void SonosUI::drawScreen(const NowPlaying& np)
{
    const int W        = M5.Display.width();  // 240
    const int H        = M5.Display.height(); // 135
    const int CONTENT_H = H - CONTENT_Y0;
    const int TEXT_W   = W - TEXT_X - 4;

    // Clear content area only (preserve status strip drawn by drawStatusBar)
    M5.Display.fillRect(0, CONTENT_Y0, W, CONTENT_H, BG_COLOR);

    // --- Icon (vertically centred in content area) ---
    int iconCY = CONTENT_Y0 + CONTENT_H / 2;
    drawStateIcon(np.state, ICON_CX, iconCY, 18);

    // --- Text column ---
    int y = CONTENT_Y0 + 4;

    // Title (size 2, bold, 2 lines max)
    M5.Display.setTextColor(TITLE_COLOR, BG_COLOR);
    drawWrapped(np.title.length() > 0 ? np.title : "(no title)",
                TEXT_X, y, TEXT_W, 2, 2);

    y += 3;

    // Artist (size 2, 1 line)
    M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
    drawWrapped(np.artist, TEXT_X, y, TEXT_W, 1, 2);

    y += 3;

    // Album (size 2, dimmer, 2 lines)
    M5.Display.setTextColor(ALBUM_COLOR, BG_COLOR);
    drawWrapped(np.album, TEXT_X, y, TEXT_W, 2, 2);

    // Repaint status bar over the freshly cleared screen
    _lastClockMin = -1;
    _lastBatPct   = -2;
    drawStatusBar();
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void SonosUI::drawStateIcon(TransportState state, int cx, int cy, int size)
{
    uint32_t col;
    switch (state) {
        case TransportState::PLAYING: col = PLAY_COLOR;  break;
        case TransportState::PAUSED:  col = PAUSE_COLOR; break;
        default:                      col = STOP_COLOR;  break;
    }

    int h = size, w = size;

    if (state == TransportState::PLAYING) {
        for (int row = -h; row <= h; row++) {
            int half = (int)((float)(h - abs(row)) / h * w);
            M5.Display.drawFastHLine(cx, cy + row, half, col);
        }
    } else if (state == TransportState::PAUSED) {
        int barW = w / 3;
        M5.Display.fillRect(cx - barW - 2, cy - h, barW, h * 2, col);
        M5.Display.fillRect(cx + 2,        cy - h, barW, h * 2, col);
    } else {
        M5.Display.fillRect(cx - w / 2, cy - h / 2, w, h, col);
    }
}

int SonosUI::drawWrapped(const String& text, int x, int& cursorY,
                          int maxWidth, int maxLines, uint8_t textSize)
{
    M5.Display.setTextSize(textSize);
    const int charW       = 6 * textSize;
    const int lineH       = 8 * textSize;
    const int charsPerLine = maxWidth / charW;

    if (text.length() == 0) return 0;

    int lines   = 0;
    int start   = 0;
    int textLen = (int)text.length();

    while (start < textLen && lines < maxLines) {
        int remaining = textLen - start;
        int take      = min(remaining, charsPerLine);

        if (remaining > charsPerLine) {
            int spacePos = -1;
            for (int i = start + take - 1; i > start; i--) {
                if (text[i] == ' ') { spacePos = i; break; }
            }
            if (spacePos > start) take = spacePos - start;
        }

        String chunk = text.substring(start, start + take);

        if (lines == maxLines - 1 && start + take < textLen) {
            if ((int)chunk.length() > charsPerLine - 1)
                chunk = chunk.substring(0, charsPerLine - 1);
            chunk += "\x85";
        }

        M5.Display.setCursor(x, cursorY);
        M5.Display.print(chunk);
        cursorY += lineH;

        start += take;
        if (start < textLen && text[start] == ' ') start++;
        lines++;
    }
    return lines;
}
