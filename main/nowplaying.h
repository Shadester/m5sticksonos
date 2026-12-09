#pragma once
#include <string>

enum class TransportState { PLAYING, PAUSED, STOPPED, TRANSITIONING, UNKNOWN };

struct NowPlaying {
    std::string title;
    std::string artist;
    std::string album;
    TransportState state = TransportState::UNKNOWN;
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
