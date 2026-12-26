// Wi-Fi + MicroLink + proxy, con log de memoria.
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "microlink.h"
#include "nvs_flash.h"
#include "proxy.h"
#include "secrets.h"

static const char *TAG = "main";
static EventGroupHandle_t s_wifi;
#define GOT_IP BIT0

static void heap_log(const char *when)
{
    ESP_LOGI(TAG, "HEAP %-9s t=%llds libre=%u min=%u bloque_max=%u", when,
             esp_timer_get_time() / 1000000,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DEFAULT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_DEFAULT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT) {
        xEventGroupSetBits(s_wifi, GOT_IP);
        return;
    }
    if (id == WIFI_EVENT_STA_DISCONNECTED)
        ESP_LOGW(TAG, "Wi-Fi caido, razon=%d",
                 ((wifi_event_sta_disconnected_t *)data)->reason);
    if (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)
        esp_wifi_connect(); // ponytail: reintenta sin backoff; agregarlo si satura el router
}

static void wifi_start(void)
{
    s_wifi = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL));
    wifi_config_t cfg = { .sta = { .ssid = WIFI_SSID, .password = WIFI_PASS } };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    xEventGroupWaitBits(s_wifi, GOT_IP, pdFALSE, pdTRUE, portMAX_DELAY);
}

void app_main(void)
{
    ESP_LOGI(TAG, "reset_reason=%d", esp_reset_reason());
    heap_log("boot");

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    wifi_start();
    heap_log("wifi");

    microlink_config_t cfg = {
        .auth_key = TS_AUTH_KEY,
        .device_name = "esp-proxy",
        .max_peers = CONFIG_ML_MAX_PEERS,
    };
    microlink_t *ml = microlink_init(&cfg);
    if (!ml) {
        ESP_LOGE(TAG, "microlink_init fallo");
        return;
    }
    ESP_ERROR_CHECK(microlink_start(ml));

    bool started = false, was = false;
    int drops = 0;
    for (int s = 0;; s++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        bool now = microlink_is_connected(ml);
        if (now && !was) {
            char ip[16];
            microlink_ip_to_str(microlink_get_vpn_ip(ml), ip);
            ESP_LOGI(TAG, "tailnet CONECTADO ip=%s peers=%d", ip, microlink_get_peer_count(ml));
            if (!started) {
                started = true;
                proxy_start(ml);
            }
            heap_log("tailnet");
        } else if (!now && was) {
            drops++;
            ESP_LOGW(TAG, "tailnet caido, estado=%d", microlink_get_state(ml));
        }
        was = now;
        if (s % 60 == 59) {
            ESP_LOGI(TAG, "estado=%d caidas=%d", microlink_get_state(ml), drops);
            heap_log("periodico");
        }
    }
}
