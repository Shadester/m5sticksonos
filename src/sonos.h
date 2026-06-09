#pragma once
#include <Arduino.h>

enum class TransportState {
    PLAYING,
    PAUSED,
    STOPPED,
    TRANSITIONING,
    UNKNOWN
};

struct NowPlaying {
    String title;
    String artist;
    String album;
    TransportState state;
    int elapsedSec  = -1; // seconds into track (-1 = unknown / not applicable)
    int durationSec = -1; // track length in seconds (-1 = unknown / stream)

    // Progress fields intentionally excluded: advancing position must not
    // trigger a full drawScreen() repaint, only the progress bar updates.
    bool operator==(const NowPlaying& o) const {
        return title == o.title && artist == o.artist &&
               album == o.album && state == o.state;
    }
    bool operator!=(const NowPlaying& o) const { return !(*this == o); }
};

class SonosClient {
public:
    SonosClient(const char* ip, uint16_t port = 1400);

    bool        play();
    bool        pause();
    bool        next();
    void        toggle();           // queries state, then plays or pauses

    TransportState getState();
    NowPlaying     getNowPlaying(); // title + artist + state in one shot

private:
    const char* _ip;
    uint16_t    _port;

    // Posts one SOAP action to AVTransport; returns the raw response body.
    String soapRequest(const char* action, const String& innerBody);

    // Extracts the text between openTag and closeTag in src.
    // Returns empty string if not found.
    static String between(const String& src,
                          const char*   openTag,
                          const char*   closeTag);

    // HTML-unescapes &lt; &gt; &amp; &quot; &apos;
    static String htmlUnescape(const String& s);

    static TransportState parseState(const String& raw);
};
