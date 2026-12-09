#pragma once
#include <cstdint>
#include <string>
#include "esp_http_client.h"
#include "nowplaying.h"

// Sonos AVTransport over SOAP. All calls block (up to the HTTP timeout) and must
// come from a single task. One keep-alive connection is reused between calls.
class SonosClient {
public:
    SonosClient(const char* ip, uint16_t port) : _ip(ip), _port(port) {}

    bool play();
    bool pause();
    bool next();
    void toggle();                  // queries state, then plays or pauses

    TransportState getState();
    NowPlaying     getNowPlaying(); // title + artist + state

    void close();                   // drop the connection (idle sockets keep lwIP timers running)

private:
    struct Response { std::string body; bool overflow = false; };

    const char*              _ip;
    uint16_t                 _port;
    esp_http_client_handle_t _http = nullptr;
    Response                 _resp;

    static esp_err_t onEvent(esp_http_client_event_t* e);
    // Posts one SOAP action; returns the raw response body, "" on failure.
    std::string soap(const char* action, const std::string& innerBody);
};
