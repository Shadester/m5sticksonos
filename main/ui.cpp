#include "ui.h"
#include <M5Unified.h>
#include <cstdlib>
#include <cstring>
#include <time.h>

// Colour palette
static const uint32_t BG_COLOR      = 0x1a1a2e; // deep navy
static const uint32_t TITLE_COLOR   = 0xffffff; // white
static const uint32_t ARTIST_COLOR  = 0xbbbbbb; // light grey
static const uint32_t ALBUM_COLOR   = 0x666666; // dim grey
static const uint32_t PLAY_COLOR    = 0x00e676; // green
static const uint32_t PAUSE_COLOR   = 0xffa726; // amber
static const uint32_t STOP_COLOR    = 0x78909c; // steel blue-grey
static const uint32_t BAT_OK_COLOR  = 0x00e676; // green  (> 20 %)
static const uint32_t BAT_LOW_COLOR = 0xff5252; // red   (<= 20 %)
static const uint32_t BAR_COLOR     = 0x333355; // subtle separator
static const uint32_t PROG_BG_COLOR = 0x333355; // progress bar track

// Layout constants (240 × 135 landscape)
static const int STATUS_H   = 18;          // status strip height
static const int CONTENT_Y0 = STATUS_H + 2;
static const int TEXT_X0    = 4;           // full-width text column start
static const int PROG_H     = 5;           // progress bar height (px)
static const int PROG_Y     = 135 - PROG_H; // pinned to bottom row

// ---------------------------------------------------------------------------
// Fonts: DejaVu looks best but only has ASCII (anything else draws as a box).
// A line with any other character switches to efont (Latin, Greek, Cyrillic, kana, kanji).
// ---------------------------------------------------------------------------
static bool isAscii(const std::string& s)
{
    for (unsigned char c : s) if (c >= 0x80) return false;
    return true;
}

static const lgfx::IFont* fontFor(const std::string& s, const lgfx::IFont* ascii, const lgfx::IFont* wide)
{
    return isAscii(s) ? ascii : wide;
}

// ---------------------------------------------------------------------------
// Initialisation
// ---------------------------------------------------------------------------
void SonosUI::invalidate()
{
    _last         = NowPlaying{};
    _lastClockMin = -1;
    _lastBatPct   = -2;
    _lastFillW    = -1;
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
    // Failed query (UNKNOWN) or track change in progress: keep what is on screen
    // instead of painting "(no title)".
    if (np.title.empty() && (np.state == TransportState::UNKNOWN ||
                                   np.state == TransportState::TRANSITIONING)) return;
    if (np != _last) {
        _last = np;
        drawScreen(np); // also calls drawStatusBar + drawProgressBar inside
    } else {
        drawStatusBar();
        drawProgressBar(np);
    }
}

void SonosUI::showStatus(const char* msg)
{
    if (!_initialised) return;
    M5.Display.fillScreen(BG_COLOR);
    M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
    M5.Display.setFont(&fonts::DejaVu18);
    M5.Display.setTextSize(1);
    M5.Display.setCursor(4, 60);
    M5.Display.print(msg);
    _last         = NowPlaying{};
    _lastClockMin = -1;
    _lastBatPct   = -2;
    _lastFillW    = -1;
}

// ---------------------------------------------------------------------------
// Battery percentage. The cell has no fuel gauge: only its voltage is known, and the
// voltage moves with load and charging. Fitted to this unit's readings:
//   3.30 V = 0 %, 4.10 V = 100 % (the charger stops at about 4.10 V).
//   awake on battery: WiFi and backlight pull the voltage ~30 mV below its rested value
//   charging: the charger lifts it ~40 mV (30-60 mV seen)
// Smoothed so the number drifts instead of jumping; unplugging or plugging in restarts it.
// ---------------------------------------------------------------------------
static constexpr int EMPTY_MV     = 3300;
static constexpr int FULL_MV      = 4100;
static constexpr int LOAD_SAG_MV  = 30;
static constexpr int CHARGE_LIFT_MV = 40;

int SonosUI::readBatteryPercent(int& mode)
{
    int sum = 0;
    for (int i = 0; i < 5; i++) sum += M5.Power.getBatteryVoltage();
    int mv = sum / 5;
    if (mv <= 0) { mode = 0; return -1; } // read error

    bool onUsb = M5.Power.getVBUSVoltage() > 2000;
    mode = !onUsb ? 0 : (M5.Power.isCharging() ? 1 : 2);

    int adj = (mode == 0) ? mv + LOAD_SAG_MV : (mode == 1) ? mv - CHARGE_LIFT_MV : mv;
    float target = (adj - EMPTY_MV) * 100.0f / (FULL_MV - EMPTY_MV);
    target = target < 0 ? 0 : (target > 100 ? 100 : target);

    if (_batPct < 0 || mode != _batMode) _batPct = target;   // first reading, or plugged/unplugged
    else                                 _batPct += 0.3f * (target - _batPct);
    _batMode = mode;
    return (int)(_batPct + 0.5f);
}

// ---------------------------------------------------------------------------
// Status strip: time (left) + battery (right)
// ---------------------------------------------------------------------------
void SonosUI::drawStatusBar()
{
    if (!_initialised) return;

    struct tm t;
    time_t    now        = time(nullptr);
    bool      timeSynced = now > 1000000000; // SNTP (or the RTC after deep sleep) has set it
    if (timeSynced) localtime_r(&now, &t);
    int       curMin     = timeSynced ? t.tm_hour * 60 + t.tm_min : -1;
    int mode; // 0 on battery, 1 charging, 2 plugged in and full
    int pct = readBatteryPercent(mode);

    // Redraw when the minute or the shown text changes (a few points of drift are not worth a repaint).
    bool batChanged = (mode != _lastBatMode) || abs(pct - _lastBatPct) >= 2;
    if (curMin == _lastClockMin && !batChanged) return;
    _lastClockMin = curMin;
    _lastBatPct   = pct;
    _lastBatMode  = mode;

    const int W = M5.Display.width();

    M5.Display.fillRect(0, 0, W, STATUS_H, BG_COLOR);
    M5.Display.drawFastHLine(0, STATUS_H, W, BAR_COLOR);

    // --- State glyph (top-left) ---
    drawStateIcon(_last.state, 8, STATUS_H / 2, 7);

    // --- Clock (left, after glyph) ---
    M5.Display.setFont(&fonts::Font0);
    M5.Display.setTextSize(2);
    M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
    M5.Display.setCursor(22, 1);
    if (timeSynced) {
        char buf[6];
        snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
        M5.Display.print(buf);
    } else {
        M5.Display.print("--:--");
    }

    // --- Battery (right) ---
    if (pct >= 0) {
        char buf[16];
        if (mode == 2)      snprintf(buf, sizeof(buf), "FULL");
        else if (mode == 1) snprintf(buf, sizeof(buf), "+%d%%", pct);
        else                snprintf(buf, sizeof(buf), "%d%%", pct);
        uint32_t col = (mode == 0 && pct <= 20) ? BAT_LOW_COLOR : BAT_OK_COLOR;
        M5.Display.setTextColor(col, BG_COLOR);
        int textW = strlen(buf) * 12;
        M5.Display.setCursor(W - textW - 2, 1);
        M5.Display.print(buf);
    }
}

// ---------------------------------------------------------------------------
// Full screen repaint (called when track changes)
// ---------------------------------------------------------------------------

void SonosUI::drawScreen(const NowPlaying& np)
{
    const int W = M5.Display.width();   // 240
    const int H = M5.Display.height();  // 135
    const int TEXT_W = W - TEXT_X0 - 4;
    // Content area sits between the status bar separator and the progress bar.
    const int CONTENT_Y1 = PROG_Y - 2;          // bottom of content (exclusive)
    const int CONTENT_H  = CONTENT_Y1 - CONTENT_Y0;

    M5.Display.fillRect(0, CONTENT_Y0, W, H - CONTENT_Y0, BG_COLOR);

    const std::string titleStr = np.title.empty() ? "(no title)" : np.title;
    const lgfx::IFont* titleFont  = fontFor(titleStr,  &fonts::DejaVu24, &fonts::efontJA_24);
    const lgfx::IFont* artistFont = fontFor(np.artist, &fonts::DejaVu18, &fonts::efontJA_16);
    const lgfx::IFont* albumFont  = fontFor(np.album,  &fonts::DejaVu12, &fonts::efontJA_12);

    // Pre-measure how many lines title will occupy so we can centre the block.
    M5.Display.setTextSize(1);
    M5.Display.setFont(titleFont);
    const int titleH  = M5.Display.fontHeight(); // px per line
    M5.Display.setFont(artistFont);
    const int artistH = M5.Display.fontHeight();
    M5.Display.setFont(albumFont);
    const int albumH  = M5.Display.fontHeight();

    // Decide title line count (1 or 2) by measuring the first word fit.
    M5.Display.setFont(titleFont);
    M5.Display.setTextSize(1);
    int titleLines = (M5.Display.textWidth(titleStr.c_str()) <= TEXT_W) ? 1 : 2;

    const int GAP = 3;
    const bool showArtist = !np.artist.empty();
    const bool showAlbum  = !np.album.empty();

    int blockH = titleLines * titleH
               + (showArtist ? GAP + artistH : 0)
               + (showAlbum  ? GAP + albumH  : 0);

    // Vertically centre the block in the content area.
    int y = CONTENT_Y0 + (CONTENT_H - blockH) / 2;
    if (y < CONTENT_Y0 + 2) y = CONTENT_Y0 + 2;

    // Title — DejaVu24, white, up to 2 lines
    M5.Display.setTextColor(TITLE_COLOR, BG_COLOR);
    drawWrapped(titleStr, TEXT_X0, y, TEXT_W, 2, titleFont);

    // Artist — DejaVu18, light grey, 1 line
    if (showArtist) {
        y += GAP;
        M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
        drawWrapped(np.artist, TEXT_X0, y, TEXT_W, 1, artistFont);
    }

    // Album — DejaVu12, dim, 1 line
    if (showAlbum) {
        y += GAP;
        M5.Display.setTextColor(ALBUM_COLOR, BG_COLOR);
        drawWrapped(np.album, TEXT_X0, y, TEXT_W, 1, albumFont);
    }

    // Force full repaint of status bar and progress bar.
    _lastClockMin = -1;
    _lastBatPct   = -2;
    _lastFillW    = -1;
    drawStatusBar();
    drawProgressBar(np);
}

// ---------------------------------------------------------------------------
// Progress bar (full-width, bottom of screen)
// ---------------------------------------------------------------------------

void SonosUI::drawProgressBar(const NowPlaying& np)
{
    if (!_initialised) return;

    const int W = M5.Display.width();

    if (np.durationSec <= 0) {
        // No duration (stream / unknown) — clear the bar area and reset.
        if (_lastFillW != 0) {
            M5.Display.fillRect(0, PROG_Y, W, PROG_H, BG_COLOR);
            _lastFillW = 0;
        }
        return;
    }

    int elapsed = np.elapsedSec >= 0 ? np.elapsedSec : 0;
    if (elapsed > np.durationSec) elapsed = np.durationSec;
    int fillW = (int)((long)elapsed * W / np.durationSec);
    if (fillW > W) fillW = W;

    if (fillW == _lastFillW) return; // nothing changed, skip redraw
    _lastFillW = fillW;

    // State colour for the filled portion; dim colour for the track.
    uint32_t fillCol;
    switch (np.state) {
        case TransportState::PLAYING: fillCol = PLAY_COLOR;  break;
        case TransportState::PAUSED:  fillCol = PAUSE_COLOR; break;
        default:                      fillCol = STOP_COLOR;  break;
    }

    if (fillW > 0)   M5.Display.fillRect(0,      PROG_Y, fillW,    PROG_H, fillCol);
    if (fillW < W)   M5.Display.fillRect(fillW,  PROG_Y, W - fillW, PROG_H, PROG_BG_COLOR);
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

// Byte index of the next UTF-8 character boundary after index i.
static int nextCharBoundary(const std::string& s, int i)
{
    i++;
    while (i < (int)s.length() && (s[i] & 0xC0) == 0x80) i++;
    return i;
}

// Byte index of the previous UTF-8 character boundary before index i.
static int prevCharBoundary(const std::string& s, int i)
{
    i--;
    while (i > 0 && (s[i] & 0xC0) == 0x80) i--;
    return i;
}

int SonosUI::drawWrapped(const std::string& text, int x, int& cursorY,
                          int maxWidth, int maxLines, const lgfx::IFont* font)
{
    M5.Display.setFont(font);
    M5.Display.setTextSize(1);
    const int lineH = M5.Display.fontHeight();

    if (text.empty()) return 0;
    const std::string ellipsis = isAscii(text) ? "..." : "…"; // DejaVu has no U+2026

    int       lines = 0;
    int       pos   = 0;
    const int len   = (int)text.length();

    while (pos < len && lines < maxLines) {
        if (text[pos] == ' ') { pos++; continue; }

        // Longest prefix of the remaining text that fits in maxWidth,
        // advancing one UTF-8 character at a time so multi-byte
        // characters are never split.
        int end     = pos;
        int breakAt = -1; // last space inside the fitting prefix
        while (end < len) {
            int next = nextCharBoundary(text, end);
            if (M5.Display.textWidth(text.substr(pos, next - pos).c_str()) > maxWidth) break;
            if (text[end] == ' ') breakAt = end;
            end = next;
        }
        if (end == pos) end = nextCharBoundary(text, pos); // guarantee progress

        std::string chunk;
        if (end >= len) {                   // remainder fits entirely
            chunk = text.substr(pos);
            pos   = len;
        } else if (lines == maxLines - 1) { // out of lines: truncate + ellipsis
            while (end > pos &&
                   M5.Display.textWidth((text.substr(pos, end - pos) + ellipsis).c_str()) > maxWidth) {
                end = prevCharBoundary(text, end);
            }
            chunk = text.substr(pos, end - pos) + ellipsis;
            pos   = len;
        } else {
            if (breakAt > pos) end = breakAt; // prefer word boundary
            chunk = text.substr(pos, end - pos);
            pos   = end;
        }

        M5.Display.setCursor(x, cursorY);
        M5.Display.print(chunk.c_str());
        cursorY += lineH;
        lines++;
    }
    return lines;
}
