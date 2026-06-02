#include "ui.h"

// M5StickC Plus2 display: 135 x 240, landscape auto-rotated by M5Unified.
// We drive it in portrait (135 wide x 240 tall) — native orientation.
// Colour scheme: dark background, white title, grey artist, coloured icon.

static const uint32_t BG_COLOR     = 0x1a1a2e; // deep navy
static const uint32_t TITLE_COLOR  = 0xffffff; // white
static const uint32_t ARTIST_COLOR = 0x888888; // medium grey
static const uint32_t PLAY_COLOR   = 0x00e676; // green
static const uint32_t PAUSE_COLOR  = 0xffa726; // amber
static const uint32_t STOP_COLOR   = 0x78909c; // steel blue-grey

void SonosUI::begin()
{
    M5.Display.setRotation(1);          // landscape, button on right
    M5.Display.fillScreen(BG_COLOR);
    M5.Display.setTextColor(TITLE_COLOR, BG_COLOR);
    M5.Display.setTextSize(2);
    _initialised = true;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void SonosUI::render(const NowPlaying& np)
{
    if (!_initialised) return;
    if (np == _last) return;
    _last = np;
    drawScreen(np);
}

void SonosUI::showStatus(const String& msg)
{
    if (!_initialised) return;
    M5.Display.fillScreen(BG_COLOR);
    M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
    M5.Display.setTextSize(2);
    M5.Display.setCursor(4, 60);
    M5.Display.print(msg);
    // Reset _last so a real NowPlaying will force a redraw after this
    _last = NowPlaying{};
}

// ---------------------------------------------------------------------------
// Private rendering
// ---------------------------------------------------------------------------

void SonosUI::drawScreen(const NowPlaying& np)
{
    M5.Display.fillScreen(BG_COLOR);

    const int W = M5.Display.width();   // 240 in landscape
    const int H = M5.Display.height();  // 135 in landscape

    const int ICON_SIZE = 20;
    const int ICON_COL  = 30;           // icon centre-x (left column)
    const int TEXT_X    = ICON_COL * 2 + 4; // text starts after icon column
    const int TEXT_W    = W - TEXT_X - 4;

    // --- State icon (vertically centred, left column) ---
    drawStateIcon(np.state, ICON_COL, H / 2, ICON_SIZE);

    // --- Track title (top of right column) ---
    int y = 8;
    M5.Display.setTextColor(TITLE_COLOR, BG_COLOR);
    drawWrapped(np.title.length() > 0 ? np.title : "(no title)",
                TEXT_X, y, TEXT_W, 3, 2);

    y += 6; // gap between title and artist

    // --- Artist ---
    M5.Display.setTextColor(ARTIST_COLOR, BG_COLOR);
    drawWrapped(np.artist, TEXT_X, y, TEXT_W, 2, 1);
}

// Draws a play ▶ or pause ⏸ glyph centred on (cx, cy).
// size is the rough half-height in pixels.
void SonosUI::drawStateIcon(TransportState state, int cx, int cy, int size)
{
    uint32_t col;
    switch (state) {
        case TransportState::PLAYING:     col = PLAY_COLOR;  break;
        case TransportState::PAUSED:      col = PAUSE_COLOR; break;
        default:                          col = STOP_COLOR;  break;
    }

    int h = size;
    int w = size;

    if (state == TransportState::PLAYING) {
        // Filled triangle pointing right
        for (int row = -h; row <= h; row++) {
            int half = (int)((float)(h - abs(row)) / h * w);
            M5.Display.drawFastHLine(cx, cy + row, half, col);
        }
    } else if (state == TransportState::PAUSED) {
        // Two rectangles (pause bars)
        int barW = w / 3;
        int barH = h;
        M5.Display.fillRect(cx - barW - 2, cy - barH, barW, barH * 2, col);
        M5.Display.fillRect(cx + 2,        cy - barH, barW, barH * 2, col);
    } else {
        // Filled square (stop / unknown)
        M5.Display.fillRect(cx - w / 2, cy - h / 2, w, h, col);
    }
}

// Draws text wrapped at word boundaries, at most maxLines lines.
// Advances cursorY by lineHeight * lines drawn.
int SonosUI::drawWrapped(const String& text, int x, int& cursorY,
                          int maxWidth, int maxLines, uint8_t textSize)
{
    M5.Display.setTextSize(textSize);
    const int charW     = 6 * textSize;   // LovyanGFX default font 0: 6px per char
    const int lineH     = 8 * textSize;
    const int charsPerLine = maxWidth / charW;

    if (text.length() == 0) return 0;

    int lines   = 0;
    int start   = 0;
    int textLen = (int)text.length();

    while (start < textLen && lines < maxLines) {
        int remaining = textLen - start;
        int take      = min(remaining, charsPerLine);

        // Try to break at the last space in the window
        if (remaining > charsPerLine) {
            int spacePos = -1;
            for (int i = start + take - 1; i > start; i--) {
                if (text[i] == ' ') { spacePos = i; break; }
            }
            if (spacePos > start) {
                take = spacePos - start;
            }
        }

        String chunk = text.substring(start, start + take);

        // On the last allowed line, truncate with ellipsis if there is more
        if (lines == maxLines - 1 && start + take < textLen) {
            if ((int)chunk.length() > charsPerLine - 1)
                chunk = chunk.substring(0, charsPerLine - 1);
            chunk += "\x85"; // UTF-8 ellipsis (U+2026 is 3 bytes; use single-byte 0x85 glyph)
        }

        M5.Display.setCursor(x, cursorY);
        M5.Display.print(chunk);
        cursorY += lineH;

        // Skip any leading space on the next chunk
        start += take;
        if (start < textLen && text[start] == ' ') start++;
        lines++;
    }
    return lines;
}
