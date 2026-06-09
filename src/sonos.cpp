#include "sonos.h"
#include <HTTPClient.h>
#include <WiFiClient.h>

static const char* AVTR_SERVICE =
    "urn:schemas-upnp-org:service:AVTransport:1";

static const char* CONTROL_PATH =
    "/MediaRenderer/AVTransport/Control";

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------
SonosClient::SonosClient(const char* ip, uint16_t port)
    : _ip(ip), _port(port) {}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

String SonosClient::between(const String& src,
                             const char*   openTag,
                             const char*   closeTag)
{
    int start = src.indexOf(openTag);
    if (start < 0) return "";
    start += strlen(openTag);
    int end = src.indexOf(closeTag, start);
    if (end < 0) return "";
    return src.substring(start, end);
}

// Appends a Unicode code point to out as UTF-8.
static void appendUtf8(String& out, uint32_t cp)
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

// Decodes numeric character references (&#39; / &#xE9;) into UTF-8.
// Invalid or unterminated references are kept literally.
static String decodeNumericEntities(const String& s)
{
    int amp = s.indexOf("&#");
    if (amp < 0) return s;

    String out;
    out.reserve(s.length());
    int pos = 0;
    while (amp >= 0) {
        out += s.substring(pos, amp);
        int  i   = amp + 2;
        bool hex = (i < (int)s.length() && (s[i] == 'x' || s[i] == 'X'));
        if (hex) i++;
        uint32_t cp = 0;
        int digits = 0;
        while (i < (int)s.length() && digits < 7) {
            char c = s[i];
            int  v;
            if      (c >= '0' && c <= '9')        v = c - '0';
            else if (hex && c >= 'a' && c <= 'f') v = c - 'a' + 10;
            else if (hex && c >= 'A' && c <= 'F') v = c - 'A' + 10;
            else break;
            cp = cp * (hex ? 16 : 10) + v;
            i++; digits++;
        }
        if (digits > 0 && i < (int)s.length() && s[i] == ';' &&
            cp > 0 && cp <= 0x10FFFF) {
            appendUtf8(out, cp);
            pos = i + 1;
        } else {
            out += "&#";
            pos = amp + 2;
        }
        amp = s.indexOf("&#", pos);
    }
    out += s.substring(pos);
    return out;
}

String SonosClient::htmlUnescape(const String& s)
{
    String r = s;
    r.replace("&lt;",   "<");
    r.replace("&gt;",   ">");
    r.replace("&quot;", "\"");
    r.replace("&apos;", "'");
    r = decodeNumericEntities(r);
    // &amp; must go last so each call strips exactly one escape level
    // (the DIDL blob is double-encoded inside the SOAP response, and this
    // function is applied once to the blob and once to the fields).
    r.replace("&amp;",  "&");
    return r;
}

TransportState SonosClient::parseState(const String& raw)
{
    if (raw == "PLAYING")          return TransportState::PLAYING;
    if (raw == "PAUSED_PLAYBACK")  return TransportState::PAUSED;
    if (raw == "STOPPED")          return TransportState::STOPPED;
    if (raw == "TRANSITIONING")    return TransportState::TRANSITIONING;
    return TransportState::UNKNOWN;
}

// Converts "H:MM:SS" to total seconds; returns -1 on empty / NOT_IMPLEMENTED / 0:00:00.
static int hmsToSeconds(const String& hms)
{
    if (hms.length() == 0 || hms == "NOT_IMPLEMENTED") return -1;
    int h = 0, m = 0, s = 0;
    int c1 = hms.indexOf(':');
    if (c1 < 0) return -1;
    int c2 = hms.indexOf(':', c1 + 1);
    if (c2 < 0) return -1;
    h = hms.substring(0, c1).toInt();
    m = hms.substring(c1 + 1, c2).toInt();
    s = hms.substring(c2 + 1).toInt();
    int total = h * 3600 + m * 60 + s;
    return total > 0 ? total : -1; // 0:00:00 = no duration info
}

// Posts a SOAP action to AVTransport and returns the response body.
// Returns empty string on failure.
String SonosClient::soapRequest(const char* action, const String& innerBody)
{
    // Build SOAP action header value
    String soapAction = String(AVTR_SERVICE) + "#" + action;

    // Build URL
    String url = "http://";
    url += _ip;
    url += ":";
    url += _port;
    url += CONTROL_PATH;

    // Build body — String-based to avoid any fixed-size buffer assumption
    String envelope = String("<?xml version=\"1.0\" encoding=\"utf-8\"?>")
        + "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\""
        + " s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        + "<s:Body>" + innerBody + "</s:Body>"
        + "</s:Envelope>";

    WiFiClient wifi;
    wifi.setTimeout(6000);
    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(6000);
    http.begin(wifi, url);
    http.addHeader("Content-Type", "text/xml; charset=\"utf-8\"");
    http.addHeader("SOAPACTION", "\"" + soapAction + "\"");
    int code = http.POST(envelope);
    String body = "";
    if (code > 0) {
        body = http.getString();
        if (body.length() > 8192) {
            Serial.printf("[Sonos] %s response too large (%u bytes), discarding\n",
                          action, body.length());
            body = "";
        }
    } else {
        Serial.printf("[Sonos] %s failed: %d\n", action, code);
    }
    http.end();
    return body;
}

// ---------------------------------------------------------------------------
// Transport control
// ---------------------------------------------------------------------------

bool SonosClient::play()
{
    String body =
        "<u:Play xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">"
        "<InstanceID>0</InstanceID><Speed>1</Speed>"
        "</u:Play>";
    String resp = soapRequest("Play", body);
    return resp.length() > 0;
}

bool SonosClient::pause()
{
    String body =
        "<u:Pause xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">"
        "<InstanceID>0</InstanceID>"
        "</u:Pause>";
    String resp = soapRequest("Pause", body);
    return resp.length() > 0;
}

bool SonosClient::next()
{
    String body =
        "<u:Next xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">"
        "<InstanceID>0</InstanceID>"
        "</u:Next>";
    String resp = soapRequest("Next", body);
    return resp.length() > 0;
}

void SonosClient::toggle()
{
    TransportState s = getState();
    if (s == TransportState::PLAYING) {
        pause();
    } else {
        play();
    }
}

// ---------------------------------------------------------------------------
// State / metadata queries
// ---------------------------------------------------------------------------

TransportState SonosClient::getState()
{
    String body =
        "<u:GetTransportInfo xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">"
        "<InstanceID>0</InstanceID>"
        "</u:GetTransportInfo>";
    String resp = soapRequest("GetTransportInfo", body);
    if (resp.length() == 0) return TransportState::UNKNOWN;

    String raw = between(resp, "<CurrentTransportState>", "</CurrentTransportState>");
    return parseState(raw);
}

NowPlaying SonosClient::getNowPlaying()
{
    NowPlaying np;
    np.state = TransportState::UNKNOWN;

    String body =
        "<u:GetPositionInfo xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">"
        "<InstanceID>0</InstanceID>"
        "</u:GetPositionInfo>";
    String resp = soapRequest("GetPositionInfo", body);
    if (resp.length() == 0) return np;

    // Transport state comes from a separate GetTransportInfo, but we can
    // deduce paused/stopped from position info context.  Do a quick
    // GetTransportInfo call to fill state correctly.
    np.state = getState();

    // Progress: RelTime and TrackDuration are top-level elements in the response
    np.elapsedSec  = hmsToSeconds(between(resp, "<RelTime>",       "</RelTime>"));
    np.durationSec = hmsToSeconds(between(resp, "<TrackDuration>", "</TrackDuration>"));

    // Extract and HTML-unescape the DIDL-Lite metadata blob
    String meta = between(resp, "<TrackMetaData>", "</TrackMetaData>");
    if (meta.length() == 0) return np;
    if (meta.length() > 2048) meta = meta.substring(0, 2048);
    meta = htmlUnescape(meta);

    // Try standard track fields first
    np.title  = between(meta, "<dc:title>",   "</dc:title>");
    np.artist = between(meta, "<dc:creator>", "</dc:creator>");
    np.album  = between(meta, "<upnp:album>", "</upnp:album>");

    // Radio streams often lack dc:creator; fall back to r:streamContent
    // which commonly holds "Artist - Title" from the radio station's metadata.
    if (np.artist.length() == 0) {
        String stream = between(meta, "<r:streamContent>", "</r:streamContent>");
        if (stream.length() > 0) {
            int sep = stream.indexOf(" - ");
            if (sep > 0) {
                np.artist = stream.substring(0, sep);
                np.title  = stream.substring(sep + 3);
            } else {
                np.title = stream;
            }
        }
    }

    // Final HTML-unescape of the individual fields (can be double-encoded)
    np.title  = htmlUnescape(np.title);
    np.artist = htmlUnescape(np.artist);
    np.album  = htmlUnescape(np.album);

    return np;
}
