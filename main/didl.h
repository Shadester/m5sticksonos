#pragma once
// Sonos SOAP / DIDL-Lite parsing. Pure C++ (no ESP-IDF): host-testable, see test/.
#include <string>
#include "nowplaying.h"

namespace didl {

// Text between openTag and closeTag in src; "" if either is missing.
std::string between(const std::string& src, const char* openTag, const char* closeTag);

// Strips exactly one escape level: &lt; &gt; &quot; &apos; numeric refs, then &amp; last.
std::string unescape(const std::string& s);

// "H:MM:SS" to seconds; -1 for empty / NOT_IMPLEMENTED / 0:00:00.
int hmsToSeconds(const std::string& hms);

TransportState parseState(const std::string& raw);

// Fills title/artist/album/elapsed/duration from a GetPositionInfo response.
// Leaves np.state alone (it comes from GetTransportInfo).
void parsePosition(const std::string& resp, NowPlaying& np);

} // namespace didl
