/* WiFi SoftAP + STA para escaneo + Servidor Web */

#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "lwip/err.h"
#include "lwip/sys.h"
#include "esp_http_server.h"

#define EXAMPLE_ESP_WIFI_SSID "ESP32-SoftAP"
#define EXAMPLE_ESP_WIFI_PASS "12345678"
#define EXAMPLE_ESP_WIFI_CHANNEL 1
#define EXAMPLE_MAX_STA_CONN 4
#define MAX_SCAN_RESULTS 20
#define HTML_BUFFER_SIZE 4096

static const char *TAG = "wifi_softAP";

// ------------------ Variables globales ------------------
static wifi_ap_record_t ap_info[MAX_SCAN_RESULTS];
static uint16_t ap_count = 0;
static SemaphoreHandle_t scan_mutex;

// ------------------ Manejo de eventos Wi-Fi ------------------
static void wifi_event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) 
{
    if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t* event = (wifi_event_ap_staconnected_t*) event_data;
        ESP_LOGI(TAG, "Estación "MACSTR" se conectó, AID=%d", MAC2STR(event->mac), event->aid);
    } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t* event = (wifi_event_ap_stadisconnected_t*) event_data;
        ESP_LOGI(TAG, "Estación "MACSTR" se desconectó, AID=%d, reason=%d", MAC2STR(event->mac), event->aid, event->reason);
    }
}

// ------------------ Inicialización del SoftAP + STA ------------------
void wifi_init_ap_sta(void) 
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Crear interfaces AP y STA
    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));

    // Configurar AP
    wifi_config_t wifi_ap_config = {0};
    wifi_ap_config.ap.ssid_len = strlen(EXAMPLE_ESP_WIFI_SSID);
    strncpy((char*)wifi_ap_config.ap.ssid, EXAMPLE_ESP_WIFI_SSID, sizeof(wifi_ap_config.ap.ssid));
    strncpy((char*)wifi_ap_config.ap.password, EXAMPLE_ESP_WIFI_PASS, sizeof(wifi_ap_config.ap.password));
    wifi_ap_config.ap.channel = EXAMPLE_ESP_WIFI_CHANNEL;
    wifi_ap_config.ap.max_connection = EXAMPLE_MAX_STA_CONN;
    wifi_ap_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_ap_config.ap.pmf_cfg.required = true;
    if (strlen(EXAMPLE_ESP_WIFI_PASS) == 0) {
        wifi_ap_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA)); // Modo mixto AP+STA
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_ap_config));

    // Configurar STA sin conectarse a ninguna red por ahora
    wifi_config_t wifi_sta_config = {0};
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_sta_config));

    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "SoftAP+STA iniciado. SSID:%s, contraseña:%s, canal:%d", EXAMPLE_ESP_WIFI_SSID, EXAMPLE_ESP_WIFI_PASS, EXAMPLE_ESP_WIFI_CHANNEL);
}

// ------------------ Task de escaneo Wi-Fi ------------------
void wifi_scan_task(void *pvParameters)
{
    wifi_scan_config_t scan_config = {0};

    while (1) {
        if (xSemaphoreTake(scan_mutex, pdMS_TO_TICKS(500))) {
            esp_err_t err = esp_wifi_scan_start(&scan_config, true); // bloqueante
            if (err == ESP_OK) {
                uint16_t count = MAX_SCAN_RESULTS;
                if (esp_wifi_scan_get_ap_records(&count, ap_info) == ESP_OK) {
                    ap_count = count;
                }
            } else {
                ESP_LOGW(TAG, "Scan falló, err=%d", err);
            }
            xSemaphoreGive(scan_mutex);
        }
        vTaskDelay(pdMS_TO_TICKS(5000)); // escanear cada 5 segundos
    }
}

// ------------------ Servidor Web ------------------
esp_err_t root_get_handler(httpd_req_t *req)
{
    char *html_resp = malloc(HTML_BUFFER_SIZE);
    if (!html_resp) {
        ESP_LOGE(TAG, "No se pudo reservar memoria para HTML");
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    int offset = snprintf(html_resp, HTML_BUFFER_SIZE,
        "<!DOCTYPE html>"
        "<html><head><title>Redes WiFi</title></head><body>"
        "<h1>Redes WiFi cercanas</h1>"
        "<table border=\"1\"><tr><th>SSID</th><th>Señal (dBm)</th></tr>");

    if (xSemaphoreTake(scan_mutex, pdMS_TO_TICKS(100))) {
        for (int i = 0; i < ap_count && i < MAX_SCAN_RESULTS; i++) {
            // Filtrar: solo redes privadas con seguridad
            if (ap_info[i].authmode != WIFI_AUTH_OPEN && ap_info[i].rssi >= -95) {
                offset += snprintf(html_resp + offset, HTML_BUFFER_SIZE - offset,
                    "<tr><td>%s</td><td>%d</td></tr>",
                    (char*)ap_info[i].ssid, ap_info[i].rssi);
                if (offset >= HTML_BUFFER_SIZE - 50) break;
            }
        }
        xSemaphoreGive(scan_mutex);
    }

    snprintf(html_resp + offset, HTML_BUFFER_SIZE - offset, "</table></body></html>");

    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, html_resp, HTTPD_RESP_USE_STRLEN);

    free(html_resp);
    return ESP_OK;
}


httpd_uri_t root_uri = {
    .uri = "/",
    .method = HTTP_GET,
    .handler = root_get_handler,
    .user_ctx = NULL
};

httpd_handle_t start_webserver(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_register_uri_handler(server, &root_uri);
    }
    return server;
}

// ------------------ app_main ------------------
void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    scan_mutex = xSemaphoreCreateMutex();
    ESP_LOGI(TAG, "Inicializando SoftAP+STA");
    wifi_init_ap_sta();

    // Crear task de escaneo Wi-Fi
    xTaskCreate(wifi_scan_task, "wifi_scan_task", 4096, NULL, 5, NULL);

    // Iniciar servidor web
    start_webserver();
    ESP_LOGI(TAG, "Servidor web iniciado en http://192.168.4.1/");
}
