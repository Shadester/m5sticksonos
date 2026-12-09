#include "didl.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace didl {

std::string between(const std::string& src, const char* openTag, const char* closeTag)
{
    size_t start = src.find(openTag);
    if (start == std::string::npos) return "";
    start += strlen(openTag);
    size_t end = src.find(closeTag, start);
    if (end == std::string::npos) return "";
    return src.substr(start, end - start);
}

static void replaceAll(std::string& s, const char* from, const char* to)
{
    const size_t fl = strlen(from), tl = strlen(to);
    for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + tl))
        s.replace(p, fl, to);
}

static void appendUtf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

// &#39; / &#xE9; to UTF-8. Invalid or unterminated references are kept literally.
static std::string decodeNumeric(const std::string& s)
{
    size_t amp = s.find("&#");
    if (amp == std::string::npos) return s;

    std::string out;
    out.reserve(s.size());
    size_t pos = 0;
    while (amp != std::string::npos) {
        out.append(s, pos, amp - pos);
        size_t i   = amp + 2;
        bool   hex = (i < s.size() && (s[i] == 'x' || s[i] == 'X'));
        if (hex) i++;
        uint32_t cp = 0;
        int digits = 0;
        while (i < s.size() && digits < 7) {
            char c = s[i];
            int  v;
            if      (c >= '0' && c <= '9')        v = c - '0';
            else if (hex && c >= 'a' && c <= 'f') v = c - 'a' + 10;
            else if (hex && c >= 'A' && c <= 'F') v = c - 'A' + 10;
            else break;
            cp = cp * (hex ? 16 : 10) + v;
            i++; digits++;
        }
        if (digits > 0 && i < s.size() && s[i] == ';' && cp > 0 && cp <= 0x10FFFF) {
            appendUtf8(out, cp);
            pos = i + 1;
        } else {
            out += "&#";
            pos = amp + 2;
        }
        amp = s.find("&#", pos);
    }
    out.append(s, pos, std::string::npos);
    return out;
}

std::string unescape(const std::string& s)
{
    std::string r = s;
    replaceAll(r, "&lt;",   "<");
    replaceAll(r, "&gt;",   ">");
    replaceAll(r, "&quot;", "\"");
    replaceAll(r, "&apos;", "'");
    r = decodeNumeric(r);
    // &amp; must go last so each call strips exactly one escape level (the DIDL
    // blob is double-encoded inside the SOAP response and is unescaped twice).
    replaceAll(r, "&amp;", "&");
    return r;
}

int hmsToSeconds(const std::string& hms)
{
    if (hms.empty() || hms == "NOT_IMPLEMENTED") return -1;
    size_t c1 = hms.find(':');
    if (c1 == std::string::npos) return -1;
    size_t c2 = hms.find(':', c1 + 1);
    if (c2 == std::string::npos) return -1;
    int total = atoi(hms.substr(0, c1).c_str()) * 3600 +
                atoi(hms.substr(c1 + 1, c2 - c1 - 1).c_str()) * 60 +
                atoi(hms.substr(c2 + 1).c_str());
    return total > 0 ? total : -1; // 0:00:00 = no duration info
}

TransportState parseState(const std::string& raw)
{
    if (raw == "PLAYING")         return TransportState::PLAYING;
    if (raw == "PAUSED_PLAYBACK") return TransportState::PAUSED;
    if (raw == "STOPPED")         return TransportState::STOPPED;
    if (raw == "TRANSITIONING")   return TransportState::TRANSITIONING;
    return TransportState::UNKNOWN;
}

void parsePosition(const std::string& resp, NowPlaying& np)
{
    np.elapsedSec  = hmsToSeconds(between(resp, "<RelTime>",       "</RelTime>"));
    np.durationSec = hmsToSeconds(between(resp, "<TrackDuration>", "</TrackDuration>"));

    std::string meta = between(resp, "<TrackMetaData>", "</TrackMetaData>");
    if (meta.empty()) return;
    if (meta.size() > 2048) meta.resize(2048);
    meta = unescape(meta);

    np.title  = between(meta, "<dc:title>",   "</dc:title>");
    np.artist = between(meta, "<dc:creator>", "</dc:creator>");
    np.album  = between(meta, "<upnp:album>", "</upnp:album>");

    // Radio streams often lack dc:creator; r:streamContent commonly holds
    // "Artist - Title" from the station's metadata.
    if (np.artist.empty()) {
        std::string stream = between(meta, "<r:streamContent>", "</r:streamContent>");
        if (!stream.empty()) {
            size_t sep = stream.find(" - ");
            if (sep != std::string::npos && sep > 0) {
                np.artist = stream.substr(0, sep);
                np.title  = stream.substr(sep + 3);
            } else {
                np.title = stream;
            }
        }
    }

    // Fields can be double-encoded: one more level.
    np.title  = unescape(np.title);
    np.artist = unescape(np.artist);
    np.album  = unescape(np.album);
}

} // namespace didl
