// Host check for the SOAP/DIDL parsing.
//   c++ -std=c++17 -Imain test/didl_test.cpp main/didl.cpp -o /tmp/didl_test && /tmp/didl_test
#include <cassert>
#include <cstdio>
#include "didl.h"

int main()
{
    using namespace didl;

    assert(unescape("&amp;lt;") == "&lt;");               // exactly one level
    assert(unescape("Don&#39;t &#xE9;") == "Don't \xC3\xA9");
    assert(unescape("a &#; b &#x") == "a &#; b &#x");     // invalid refs kept
    assert(hmsToSeconds("0:03:25") == 205);
    assert(hmsToSeconds("0:00:00") == -1);
    assert(hmsToSeconds("NOT_IMPLEMENTED") == -1);
    assert(parseState("PAUSED_PLAYBACK") == TransportState::PAUSED);

    // Double-encoded track: "Rock & Roll" by "Sigur Rós".
    NowPlaying np;
    parsePosition(
        "<RelTime>0:01:05</RelTime><TrackDuration>0:03:25</TrackDuration>"
        "<TrackMetaData>&lt;DIDL-Lite&gt;&lt;item&gt;"
        "&lt;dc:title&gt;Rock &amp;amp; Roll&lt;/dc:title&gt;"
        "&lt;dc:creator&gt;Sigur R&amp;#xF3;s&lt;/dc:creator&gt;"
        "&lt;upnp:album&gt;Album&lt;/upnp:album&gt;"
        "&lt;/item&gt;&lt;/DIDL-Lite&gt;</TrackMetaData>", np);
    assert(np.title == "Rock & Roll");
    assert(np.artist == "Sigur R\xC3\xB3s");
    assert(np.album == "Album");
    assert(np.elapsedSec == 65 && np.durationSec == 205);

    // Radio: no creator, "Artist - Title" in streamContent.
    NowPlaying radio;
    parsePosition("<TrackMetaData>&lt;item&gt;&lt;r:streamContent&gt;Abba - Waterloo"
                  "&lt;/r:streamContent&gt;&lt;/item&gt;</TrackMetaData>", radio);
    assert(radio.artist == "Abba" && radio.title == "Waterloo");

    // Progress alone must not make two tracks differ.
    NowPlaying a = np, b = np;
    b.elapsedSec = 99;
    assert(a == b);

    puts("didl_test ok");
    return 0;
}
