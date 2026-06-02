#include "sonos.h"
#include <HTTPClient.h>
#include <WiFiClient.h>

// ---------------------------------------------------------------------------
// SOAP envelope template — action name and inner body are injected
// ---------------------------------------------------------------------------
static const char* SOAP_ENVELOPE =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\""
    " s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
    "<s:Body>%s</s:Body>"
    "</s:Envelope>";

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

    // Build body
    char envelope[2048];
    snprintf(envelope, sizeof(envelope), SOAP_ENVELOPE, innerBody.c_str());

    Serial.printf("[Sonos] %s -> %s\n", action, url.c_str());
    WiFiClient wifi;
    wifi.setTimeout(6000); // socket-level read timeout (ms)
    HTTPClient http;
    http.setConnectTimeout(5000); // 5 s TCP connect
    http.setTimeout(6000);        // 6 s HTTP read
    Serial.println("[Sonos] http.begin...");
    http.begin(wifi, url);
    http.addHeader("Content-Type", "text/xml; charset=\"utf-8\"");
    http.addHeader("SOAPACTION", "\"" + soapAction + "\"");
    Serial.println("[Sonos] http.POST...");
    int code = http.POST(envelope);
    Serial.printf("[Sonos] POST done, code=%d\n", code);
    String body = "";
    if (code > 0) {
        body = http.getString();
    } else {
        Serial.printf("[Sonos] SOAP %s failed: %d\n", action, code);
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
    meta = htmlUnescape(meta);

    // Try standard track fields first
    np.title  = between(meta, "<dc:title>",   "</dc:title>");
    np.artist = between(meta, "<dc:creator>", "</dc:creator>");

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
                np.title = stream; // whole string is the title
            }
        }
    }

    // Final HTML-unescape of the individual fields (can be double-encoded)
    np.title  = htmlUnescape(np.title);
    np.artist = htmlUnescape(np.artist);

    Serial.printf("[Sonos] title='%s' artist='%s' state=%d\n",
                  np.title.c_str(), np.artist.c_str(), (int)np.state);
    return np;
}
