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

String SonosClient::htmlUnescape(const String& s)
{
    String r = s;
    r.replace("&amp;",  "&");
    r.replace("&lt;",   "<");
    r.replace("&gt;",   ">");
    r.replace("&quot;", "\"");
    r.replace("&apos;", "'");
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
