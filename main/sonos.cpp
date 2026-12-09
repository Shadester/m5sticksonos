#include "sonos.h"
#include "didl.h"
#include "esp_log.h"

static const char* TAG = "sonos";

static const char*  AVTR_SERVICE = "urn:schemas-upnp-org:service:AVTransport:1";
static const char*  CONTROL_PATH = "/MediaRenderer/AVTransport/Control";
static const size_t MAX_BODY     = 8192;

esp_err_t SonosClient::onEvent(esp_http_client_event_t* e)
{
    auto* r = static_cast<Response*>(e->user_data);
    if (e->event_id == HTTP_EVENT_ON_DATA && r) {
        if (r->body.size() + e->data_len > MAX_BODY) r->overflow = true;
        else r->body.append(static_cast<const char*>(e->data), e->data_len);
    }
    return ESP_OK;
}

std::string SonosClient::soap(const char* action, const std::string& innerBody)
{
    if (!_http) {
        esp_http_client_config_t cfg = {};
        cfg.host              = _ip;
        cfg.port              = _port;
        cfg.path              = CONTROL_PATH;
        cfg.method            = HTTP_METHOD_POST;
        cfg.transport_type    = HTTP_TRANSPORT_OVER_TCP;
        cfg.timeout_ms        = 3000; // LAN replies take ~0.1 s; a stall should not block the buttons for long
        cfg.keep_alive_enable = true;
        cfg.buffer_size       = 1024;
        cfg.event_handler     = onEvent;
        cfg.user_data         = &_resp;
        _http = esp_http_client_init(&cfg);
        if (!_http) return "";
    }

    const std::string envelope =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\""
        " s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body>" + innerBody + "</s:Body></s:Envelope>";
    const std::string soapAction = std::string("\"") + AVTR_SERVICE + "#" + action + "\"";

    // Twice: an idle keep-alive socket may have been closed by the speaker.
    for (int attempt = 0; attempt < 2; attempt++) {
        _resp.body.clear();
        _resp.overflow = false;
        esp_http_client_set_header(_http, "Content-Type", "text/xml; charset=\"utf-8\"");
        esp_http_client_set_header(_http, "SOAPACTION", soapAction.c_str());
        esp_http_client_set_post_field(_http, envelope.data(), (int)envelope.size());

        esp_err_t err = esp_http_client_perform(_http);
        if (err == ESP_OK) {
            if (_resp.overflow) {
                ESP_LOGW(TAG, "%s response over %u bytes, discarding", action, (unsigned)MAX_BODY);
                return "";
            }
            return _resp.body;
        }
        ESP_LOGW(TAG, "%s failed: %s", action, esp_err_to_name(err));
        esp_http_client_close(_http);
    }
    return "";
}

void SonosClient::close()
{
    if (_http) esp_http_client_close(_http);
}

// ---------------------------------------------------------------------------
// Transport control
// ---------------------------------------------------------------------------

static std::string simple(const char* action, const char* extra = "")
{
    return std::string("<u:") + action + " xmlns:u=\"" + AVTR_SERVICE + "\">"
           "<InstanceID>0</InstanceID>" + extra + "</u:" + action + ">";
}

bool SonosClient::play()  { return !soap("Play",  simple("Play", "<Speed>1</Speed>")).empty(); }
bool SonosClient::pause() { return !soap("Pause", simple("Pause")).empty(); }
bool SonosClient::next()  { return !soap("Next",  simple("Next")).empty(); }

void SonosClient::toggle()
{
    if (getState() == TransportState::PLAYING) pause();
    else play();
}

// ---------------------------------------------------------------------------
// State / metadata queries
// ---------------------------------------------------------------------------

TransportState SonosClient::getState()
{
    std::string resp = soap("GetTransportInfo", simple("GetTransportInfo"));
    if (resp.empty()) return TransportState::UNKNOWN;
    return didl::parseState(didl::between(resp, "<CurrentTransportState>", "</CurrentTransportState>"));
}

NowPlaying SonosClient::getNowPlaying()
{
    NowPlaying np;
    std::string resp = soap("GetPositionInfo", simple("GetPositionInfo"));
    if (resp.empty()) return np;

    np.state = getState();
    didl::parsePosition(resp, np);
    return np;
}
