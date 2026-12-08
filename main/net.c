#include "net.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "nvs.h"

#define HOSTNAME "tangloader"

static esp_netif_t *s_netif;
static bool s_have_creds, s_connected;
static char s_ssid[33];
static int s_retries;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_have_creds) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        if (s_have_creds) {
            /* keep trying; back off a little after repeated failures */
            if (++s_retries == 5) printf("wifi: still not connected to '%s'\n", s_ssid);
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        s_connected = true;
        s_retries = 0;
        static bool sntp_on; /* the clock, for save-state ages and file dates */
        if (!sntp_on) {
            esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            c.wait_for_sync = false;
            sntp_on = esp_netif_sntp_init(&c) == ESP_OK;
        }
        printf("wifi: connected to '%s', http://" IPSTR "/  (http://" HOSTNAME ".local/)\n", s_ssid,
               IP2STR(&e->ip_info.ip));
    }
}

static bool load_creds(wifi_config_t *wc)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return false;
    size_t ls = sizeof wc->sta.ssid, lp = sizeof wc->sta.password;
    bool ok = nvs_get_str(h, "ssid", (char *)wc->sta.ssid, &ls) == ESP_OK &&
              nvs_get_str(h, "pass", (char *)wc->sta.password, &lp) == ESP_OK;
    nvs_close(h);
    return ok && wc->sta.ssid[0];
}

void net_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_netif, HOSTNAME);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);

    wifi_config_t wc = {0};
    s_have_creds = load_creds(&wc);
    if (s_have_creds) {
        snprintf(s_ssid, sizeof s_ssid, "%s", (char *)wc.sta.ssid);
        esp_wifi_set_config(WIFI_IF_STA, &wc);
    } else {
        printf("wifi: no credentials. Use: wifi <ssid> <password>\n");
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE); /* snappier web UI; the C3 is mains powered */

    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(HOSTNAME);
        mdns_instance_name_set("tangLoader");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
}

bool net_set_credentials(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_set_str(h, "ssid", ssid);
    nvs_set_str(h, "pass", pass);
    nvs_commit(h);
    nvs_close(h);

    wifi_config_t wc = {0};
    snprintf((char *)wc.sta.ssid, sizeof wc.sta.ssid, "%s", ssid);
    snprintf((char *)wc.sta.password, sizeof wc.sta.password, "%s", pass);
    snprintf(s_ssid, sizeof s_ssid, "%s", ssid);
    s_have_creds = true;
    s_retries = 0;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_connect();
    return true;
}

void net_describe(char *buf, size_t n)
{
    esp_netif_ip_info_t ip;
    if (s_connected && esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
        wifi_ap_record_t ap;
        int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
        snprintf(buf, n, "connected to '%s' (%d dBm), http://" IPSTR "/ , http://" HOSTNAME ".local/",
                 s_ssid, rssi, IP2STR(&ip.ip));
    } else if (s_have_creds) {
        snprintf(buf, n, "connecting to '%s'...", s_ssid);
    } else {
        snprintf(buf, n, "no credentials (wifi <ssid> <password>)");
    }
}
