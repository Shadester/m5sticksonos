#include "wifi.h"
#include <algorithm>
#include <cstring>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char* TAG = "wifi";

static const EventBits_t UP_BIT = BIT0;

static EventGroupHandle_t s_events;
static esp_timer_handle_t s_retry;
static wifi::ChangeCb     s_cb;
static int                s_failures;  // consecutive failed attempts, drives the backoff
static int64_t            s_attemptAt; // us, start of the current attempt
static int64_t            s_downSince; // us, 0 while up

static int64_t nowUs() { return esp_timer_get_time(); }

static void connectNow()
{
    s_attemptAt = nowUs();
    esp_wifi_connect();
}

static void onEvent(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        connectNow();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        auto* d = static_cast<wifi_event_sta_disconnected_t*>(data);
        bool wasUp = xEventGroupGetBits(s_events) & UP_BIT;
        xEventGroupClearBits(s_events, UP_BIT);
        if (s_downSince == 0) s_downSince = nowUs();
        ESP_LOGW(TAG, "disconnected (reason %d)", d->reason);
        if (wasUp && s_cb) s_cb(false);

        // Retry at once, then back off 0.5 s, 1 s, 2 s ... capped at 30 s.
        int failures = s_failures++;
        if (failures == 0) {
            connectNow();
        } else {
            uint32_t ms = std::min<uint32_t>(500u << std::min(failures - 1, 6), 30000u);
            esp_timer_start_once(s_retry, (uint64_t)ms * 1000);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto* ev = static_cast<ip_event_got_ip_t*>(data);
        ESP_LOGI(TAG, "connected in %lld ms, IP " IPSTR,
                 (long long)((nowUs() - s_attemptAt) / 1000), IP2STR(&ev->ip_info.ip));
        s_failures  = 0;
        s_downSince = 0;
        xEventGroupSetBits(s_events, UP_BIT);
        if (s_cb) s_cb(true);
    }
}

namespace wifi {

void start(ChangeCb cb)
{
    s_cb        = cb;
    s_events    = xEventGroupCreate();
    s_downSince = nowUs();

    esp_timer_create_args_t ta = {};
    ta.callback = [](void*) { connectNow(); };
    ta.name     = "wifi_retry";
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_retry));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t* netif = esp_netif_create_default_wifi_sta();

#if CONFIG_SONOS_STATIC_IP
    // Static address: skips DHCP.
    ESP_ERROR_CHECK(esp_netif_dhcpc_stop(netif));
    esp_netif_ip_info_t ip = {};
    esp_netif_str_to_ip4(CONFIG_SONOS_STATIC_IP_ADDR, &ip.ip);
    esp_netif_str_to_ip4(CONFIG_SONOS_STATIC_GATEWAY, &ip.gw);
    esp_netif_str_to_ip4(CONFIG_SONOS_STATIC_NETMASK, &ip.netmask);
    ESP_ERROR_CHECK(esp_netif_set_ip_info(netif, &ip));
    esp_netif_dns_info_t dns = {};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    esp_netif_str_to_ip4(CONFIG_SONOS_STATIC_DNS, &dns.ip.u_addr.ip4);
    ESP_ERROR_CHECK(esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns));
#else
    (void)netif;
#endif

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM)); // no credential writes to flash
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, onEvent, nullptr));

    wifi_config_t cfg = {};
    strlcpy(reinterpret_cast<char*>(cfg.sta.ssid), CONFIG_SONOS_WIFI_SSID, sizeof(cfg.sta.ssid));
    strlcpy(reinterpret_cast<char*>(cfg.sta.password), CONFIG_SONOS_WIFI_PASSWORD, sizeof(cfg.sta.password));
    cfg.sta.listen_interval = 10; // in modem sleep: wake for every 10th beacon (~1 s)
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));          // responsive while the screen is on; see setPowerSave()
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(44));          // 11 dBm; speaker/router is nearby
}

bool waitUp(uint32_t timeoutMs)
{
    return xEventGroupWaitBits(s_events, UP_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeoutMs)) & UP_BIT;
}

bool isUp() { return xEventGroupGetBits(s_events) & UP_BIT; }

// With modem sleep the radio only listens every listen_interval beacons (~1 s), so every
// reply from the speaker waited for the next wake-up: Sonos requests took 1.3-7 s.
void setPowerSave(bool saving)
{
    esp_wifi_set_ps(saving ? WIFI_PS_MAX_MODEM : WIFI_PS_NONE);
}

uint32_t downForMs()
{
    return (isUp() || s_downSince == 0) ? 0 : (uint32_t)((nowUs() - s_downSince) / 1000);
}

} // namespace wifi
