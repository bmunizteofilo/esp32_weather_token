/**
 * @file dashboard_service.c
 * @brief Serviço de rede responsável por provisionamento Wi-Fi, NTP, localização e clima.
 */

#include "dashboard_service.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_ip_addr.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"
#include "st7796_port.h"

/** @brief Tag de log do serviço. */
static const char *TAG = "dashboard";

/** @brief Namespace NVS usado para guardar as configurações do usuário. */
#define DASHBOARD_NVS_NAMESPACE        "dashboard"

/** @brief Chave NVS do SSID do Wi-Fi. */
#define DASHBOARD_NVS_KEY_WIFI_SSID    "wifi_ssid"

/** @brief Chave NVS da senha do Wi-Fi. */
#define DASHBOARD_NVS_KEY_WIFI_PASS    "wifi_pass"

/** @brief Chave NVS da cidade configurada. */
#define DASHBOARD_NVS_KEY_CITY         "city"

/** @brief Chave NVS do estado configurado. */
#define DASHBOARD_NVS_KEY_STATE        "state"

/** @brief Bit usado para indicar que o Wi-Fi está conectado e com IP. */
#define WIFI_CONNECTED_BIT             BIT0

/** @brief Número de falhas consecutivas antes de cair em provisionamento local. */
#define DASHBOARD_WIFI_MAX_RETRY       (5U)

/** @brief Intervalo de polling interno da task do serviço. */
#define DASHBOARD_POLL_PERIOD_MS       (1000U)

/** @brief Pausa mínima da task de rede para não monopolizar a CPU. */
#define DASHBOARD_TASK_IDLE_MS         (100U)

/** @brief Tamanho inicial reservado para respostas HTTP pequenas. */
#define HTTP_INITIAL_CAPACITY          (1024U)

/** @brief Limite de resposta aceito para payloads JSON. */
#define HTTP_JSON_MAX_SIZE             (12U * 1024U)

/** @brief Tamanho máximo aceito para o body do formulário web. */
#define HTTP_FORM_MAX_SIZE             (512U)

/** @brief Intervalo curto para nova tentativa de clima após falha. */
#define APP_WEATHER_RETRY_PERIOD_MS    (30000U)

/** @brief Nome padrão da rede de provisionamento criada pela placa. */
#define APP_PROVISION_AP_SSID          "ESP32S3-Weather-Setup"

/** @brief Senha da rede de provisionamento. Vazia para AP aberto. */
#define APP_PROVISION_AP_PASSWORD      ""

/** @brief Canal do AP de provisionamento. */
#define APP_PROVISION_AP_CHANNEL       (1U)

/** @brief País padrão usado na busca por cidade e estado. */
#define APP_DEFAULT_COUNTRY_CODE       "BR"

/** @brief Hostname mDNS anunciado pela placa. */
#define APP_MDNS_HOSTNAME              "esp32"

/** @brief Nome amigável da instância mDNS. */
#define APP_MDNS_INSTANCE_NAME         "ESP32 Weather Setup"

/** @brief Handle do grupo de eventos do Wi-Fi. */
static EventGroupHandle_t s_wifi_event_group;

/** @brief Mutex que protege o snapshot compartilhado com a camada de UI. */
static SemaphoreHandle_t s_snapshot_mutex;

/** @brief Indica se o serviço já foi inicializado. */
static bool s_started;

/** @brief Indica se a pilha Wi-Fi/NETIF já foi inicializada. */
static bool s_wifi_stack_initialized;

/** @brief Indica se o serviço mDNS já foi inicializado. */
static bool s_mdns_started;

/** @brief Snapshot global consumido pelo LVGL. */
static dashboard_snapshot_t s_snapshot;

/** @brief Handle do servidor HTTP local de configuração. */
static httpd_handle_t s_http_server;

/** @brief Interface station padrão. */
static esp_netif_t *s_sta_netif;

/** @brief Interface access point padrão. */
static esp_netif_t *s_ap_netif;

/** @brief Contador de desconexões consecutivas em modo STA. */
static uint32_t s_disconnect_count;

/** @brief Solicitação assíncrona para entrar em modo de provisionamento. */
static volatile bool s_request_provisioning_mode;

/** @brief Estrutura persistida com as preferências do usuário. */
typedef struct {
    char wifi_ssid[33];
    char wifi_password[65];
    char city[32];
    char state[32];
} dashboard_config_t;

/** @brief Cópia em RAM da configuração persistida. */
static dashboard_config_t s_config;

static char *dashboard_build_config_page(const char *mode_text, const char *ip_text,
                                         const char *ssid, const char *city, const char *state);
static void dashboard_restart_cb(void *arg);
static void dashboard_schedule_restart(void);
static void dashboard_set_status(const char *status);
static void dashboard_normalize_ascii(const char *input, char *output, size_t output_size);
static void dashboard_url_decode(char *text);
static void dashboard_nvs_get_string(nvs_handle_t handle, const char *key, char *out, size_t out_size);
static esp_err_t dashboard_load_config(void);
static esp_err_t dashboard_save_config(const dashboard_config_t *config);
static bool dashboard_has_saved_wifi_credentials(void);
static bool dashboard_has_manual_location(void);
static void dashboard_set_network_state(bool provisioning_mode, const char *ip_address);
static void dashboard_store_location(const char *city, const char *region, const char *country,
                                     const char *timezone, int utc_offset_seconds, double latitude,
                                     double longitude, bool custom_location_used);
static void dashboard_store_weather(int temperature_c_x10, int temperature_min_c_x10,
                                    int temperature_max_c_x10, int humidity_percent,
                                    int wind_speed_kmh_x10, const char *weather_desc);
static const char *dashboard_weather_code_to_text(int weather_code);
static int dashboard_parse_utc_offset_text(const char *offset_text);
static void dashboard_extract_timezone_info(const cJSON *timezone_item, char *timezone_name,
                                            size_t timezone_name_size, int *utc_offset_seconds);
static esp_err_t dashboard_http_get(const char *url, size_t max_size, uint8_t **out_data, size_t *out_size);
static esp_err_t dashboard_fetch_ip_location(void);
static esp_err_t dashboard_fetch_manual_location(void);
static esp_err_t dashboard_fetch_weather(double latitude, double longitude);
static esp_err_t dashboard_sync_time(void);
static void dashboard_wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);
static esp_err_t dashboard_http_root_get_handler(httpd_req_t *req);
static void dashboard_form_get_value(const char *body, const char *key, char *out, size_t out_size);
static esp_err_t dashboard_http_save_post_handler(httpd_req_t *req);
static esp_err_t dashboard_http_server_start(void);
static esp_err_t dashboard_wifi_stack_init(void);
static esp_err_t dashboard_mdns_start(void);
static esp_err_t dashboard_start_provisioning_mode(void);
static esp_err_t dashboard_start_station_mode(void);
static esp_err_t dashboard_resolve_location(void);
static void dashboard_service_task(void *arg);

static char *dashboard_build_config_page(const char *mode_text, const char *ip_text,
                                         const char *ssid, const char *city, const char *state)
{
    static const char *template_html =
        "<!DOCTYPE html>"
        "<html lang='pt-BR'>"
        "<head>"
        "<meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width, initial-scale=1'>"
        "<title>ESP32 Weather Setup</title>"
        "<style>"
        "body{font-family:Arial,sans-serif;background:#eef7ff;color:#163b59;margin:0;padding:24px;}"
        ".card{max-width:520px;margin:0 auto;background:#fff;border-radius:18px;padding:24px;"
        "box-shadow:0 10px 35px rgba(31,111,168,.12);border:1px solid #d6e7f5;}"
        "h1{margin:0 0 8px;font-size:28px;}p{line-height:1.5;}label{display:block;margin-top:14px;font-weight:700;}"
        "input{width:100%%;padding:12px 14px;border:1px solid #cfe1f0;border-radius:12px;box-sizing:border-box;"
        "margin-top:6px;font-size:15px;}"
        "button{margin-top:20px;width:100%%;padding:14px;border:0;border-radius:12px;background:#1f6fa8;color:#fff;"
        "font-size:16px;font-weight:700;}"
        ".meta{font-size:14px;color:#5f87a8;margin-bottom:18px;}"
        ".hint{font-size:13px;color:#6d93b0;margin-top:14px;}"
        "</style>"
        "</head>"
        "<body>"
        "<div class='card'>"
        "<h1>Configurar placa</h1>"
        "<p class='meta'>Modo atual: %s<br>IP atual: %s</p>"
        "<form method='POST' action='/save'>"
        "<label for='ssid'>SSID do Wi-Fi</label>"
        "<input id='ssid' name='ssid' maxlength='32' value='%s' placeholder='Nome da rede'>"
        "<label for='password'>Senha do Wi-Fi</label>"
        "<input id='password' name='password' type='password' maxlength='64' placeholder='Senha da rede'>"
        "<label for='state'>Estado</label>"
        "<input id='state' name='state' maxlength='31' value='%s' placeholder='Ex.: Sao Paulo'>"
        "<label for='city'>Cidade</label>"
        "<input id='city' name='city' maxlength='31' value='%s' placeholder='Ex.: Campinas'>"
        "<button type='submit'>Salvar configuracao</button>"
        "</form>"
        "<p class='hint'>Se cidade e estado forem preenchidos com valores validos, o clima sera buscado por esse local. "
        "Caso contrario, a placa usa a geolocalizacao aproximada da conexao atual.</p>"
        "</div>"
        "</body>"
        "</html>";
    size_t html_size = strlen(template_html) + strlen(mode_text) + strlen(ip_text) +
                       strlen(ssid) + strlen(city) + strlen(state) + 64U;
    char *html = calloc(1, html_size);

    if (html == NULL) {
        return NULL;
    }

    snprintf(html, html_size, template_html, mode_text, ip_text, ssid, state, city);
    return html;
}

static void dashboard_restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

static void dashboard_schedule_restart(void)
{
    esp_timer_handle_t timer = NULL;
    const esp_timer_create_args_t timer_args = {
        .callback = dashboard_restart_cb,
        .name = "cfg_restart",
    };

    if (esp_timer_create(&timer_args, &timer) == ESP_OK) {
        esp_timer_start_once(timer, 800000ULL);
    }
}

static void dashboard_set_status(const char *status)
{
    if (!s_snapshot_mutex) {
        return;
    }

    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    strlcpy(s_snapshot.status, status ? status : "", sizeof(s_snapshot.status));
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);
}

static void dashboard_normalize_ascii(const char *input, char *output, size_t output_size)
{
    size_t out = 0;
    size_t i = 0;

    if (output_size == 0) {
        return;
    }

    while (input != NULL && input[i] != '\0' && out + 1 < output_size) {
        unsigned char c = (unsigned char)input[i];

        if (c < 0x80) {
            if (isalnum(c)) {
                output[out++] = (char)tolower(c);
            } else if (c == ' ' || c == '-' || c == '_') {
                output[out++] = ' ';
            }
            i++;
            continue;
        }

        if (c == 0xC3 && input[i + 1] != '\0') {
            unsigned char next = (unsigned char)input[i + 1];
            char repl = '\0';

            switch (next) {
            case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85:
            case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5:
                repl = 'a';
                break;
            case 0x87: case 0xA7:
                repl = 'c';
                break;
            case 0x88: case 0x89: case 0x8A: case 0x8B:
            case 0xA8: case 0xA9: case 0xAA: case 0xAB:
                repl = 'e';
                break;
            case 0x8D: case 0x8E: case 0x8F:
            case 0xAD: case 0xAE: case 0xAF:
                repl = 'i';
                break;
            case 0x91: case 0xB1:
                repl = 'n';
                break;
            case 0x92: case 0x93: case 0x94: case 0x95: case 0x96:
            case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6:
                repl = 'o';
                break;
            case 0x99: case 0x9A: case 0x9B: case 0x9C:
            case 0xB9: case 0xBA: case 0xBB: case 0xBC:
                repl = 'u';
                break;
            default:
                repl = '\0';
                break;
            }

            if (repl != '\0' && out + 1 < output_size) {
                output[out++] = repl;
            }
            i += 2;
            continue;
        }

        i++;
    }

    while (out > 0 && output[out - 1] == ' ') {
        out--;
    }
    output[out] = '\0';
}

static void dashboard_url_decode(char *text)
{
    char *src = text;
    char *dst = text;

    while (*src != '\0') {
        if (*src == '+') {
            *dst++ = ' ';
            src++;
        } else if (*src == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2])) {
            char hex[3] = {src[1], src[2], '\0'};
            *dst++ = (char)strtol(hex, NULL, 16);
            src += 3;
        } else {
            *dst++ = *src++;
        }
    }

    *dst = '\0';
}

/**
 * @brief Codifica um texto simples para uso seguro em query string de URL.
 *
 * @param[in] input Texto de entrada.
 * @param[out] output Buffer de saída.
 * @param[in] output_size Tamanho do buffer de saída.
 */
static void dashboard_url_encode_component(const char *input, char *output, size_t output_size)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t out = 0;

    if (output_size == 0) {
        return;
    }

    while (input != NULL && *input != '\0' && out + 1 < output_size) {
        unsigned char c = (unsigned char)*input++;

        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            output[out++] = (char)c;
        } else if (out + 3 < output_size) {
            output[out++] = '%';
            output[out++] = hex[(c >> 4) & 0x0F];
            output[out++] = hex[c & 0x0F];
        } else {
            break;
        }
    }

    output[out] = '\0';
}

static void dashboard_nvs_get_string(nvs_handle_t handle, const char *key, char *out, size_t out_size)
{
    size_t required = out_size;

    if (out_size == 0) {
        return;
    }

    out[0] = '\0';
    if (nvs_get_str(handle, key, out, &required) != ESP_OK) {
        out[0] = '\0';
    }
}

static esp_err_t dashboard_load_config(void)
{
    nvs_handle_t nvs_handle = 0;
    esp_err_t err = nvs_open(DASHBOARD_NVS_NAMESPACE, NVS_READONLY, &nvs_handle);

    memset(&s_config, 0, sizeof(s_config));

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(err, TAG, "Falha ao abrir NVS de configuracao");

    dashboard_nvs_get_string(nvs_handle, DASHBOARD_NVS_KEY_WIFI_SSID, s_config.wifi_ssid, sizeof(s_config.wifi_ssid));
    dashboard_nvs_get_string(nvs_handle, DASHBOARD_NVS_KEY_WIFI_PASS, s_config.wifi_password, sizeof(s_config.wifi_password));
    dashboard_nvs_get_string(nvs_handle, DASHBOARD_NVS_KEY_CITY, s_config.city, sizeof(s_config.city));
    dashboard_nvs_get_string(nvs_handle, DASHBOARD_NVS_KEY_STATE, s_config.state, sizeof(s_config.state));
    nvs_close(nvs_handle);

    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    strlcpy(s_snapshot.configured_city, s_config.city, sizeof(s_snapshot.configured_city));
    strlcpy(s_snapshot.configured_state, s_config.state, sizeof(s_snapshot.configured_state));
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);

    return ESP_OK;
}

static esp_err_t dashboard_save_config(const dashboard_config_t *config)
{
    nvs_handle_t nvs_handle = 0;
    esp_err_t ret = ESP_OK;

    ESP_RETURN_ON_FALSE(config != NULL, ESP_ERR_INVALID_ARG, TAG, "Configuracao invalida");
    ESP_RETURN_ON_ERROR(nvs_open(DASHBOARD_NVS_NAMESPACE, NVS_READWRITE, &nvs_handle), TAG, "Falha ao abrir NVS");

    ret = nvs_set_str(nvs_handle, DASHBOARD_NVS_KEY_WIFI_SSID, config->wifi_ssid);
    if (ret == ESP_OK) {
        ret = nvs_set_str(nvs_handle, DASHBOARD_NVS_KEY_WIFI_PASS, config->wifi_password);
    }
    if (ret == ESP_OK) {
        ret = nvs_set_str(nvs_handle, DASHBOARD_NVS_KEY_CITY, config->city);
    }
    if (ret == ESP_OK) {
        ret = nvs_set_str(nvs_handle, DASHBOARD_NVS_KEY_STATE, config->state);
    }
    if (ret == ESP_OK) {
        ret = nvs_commit(nvs_handle);
    }
    nvs_close(nvs_handle);
    ESP_RETURN_ON_ERROR(ret, TAG, "Falha ao salvar configuracao");

    s_config = *config;
    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    strlcpy(s_snapshot.configured_city, s_config.city, sizeof(s_snapshot.configured_city));
    strlcpy(s_snapshot.configured_state, s_config.state, sizeof(s_snapshot.configured_state));
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);
    return ESP_OK;
}

static bool dashboard_has_saved_wifi_credentials(void)
{
    return s_config.wifi_ssid[0] != '\0';
}

static bool dashboard_has_manual_location(void)
{
    return s_config.city[0] != '\0' && s_config.state[0] != '\0';
}

static void dashboard_set_network_state(bool provisioning_mode, const char *ip_address)
{
    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    s_snapshot.provisioning_mode = provisioning_mode;
    strlcpy(s_snapshot.ip_address, ip_address ? ip_address : "", sizeof(s_snapshot.ip_address));
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);
}

static void dashboard_store_location(const char *city, const char *region, const char *country,
                                     const char *timezone, int utc_offset_seconds, double latitude,
                                     double longitude, bool custom_location_used)
{
    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    strlcpy(s_snapshot.city, city ? city : "", sizeof(s_snapshot.city));
    strlcpy(s_snapshot.region, region ? region : "", sizeof(s_snapshot.region));
    strlcpy(s_snapshot.country, country ? country : "", sizeof(s_snapshot.country));
    strlcpy(s_snapshot.timezone, timezone ? timezone : "", sizeof(s_snapshot.timezone));
    s_snapshot.utc_offset_seconds = utc_offset_seconds;
    s_snapshot.latitude = latitude;
    s_snapshot.longitude = longitude;
    s_snapshot.location_valid = true;
    s_snapshot.custom_location_used = custom_location_used;
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);
}

static void dashboard_store_weather(int temperature_c_x10, int temperature_min_c_x10,
                                    int temperature_max_c_x10, int humidity_percent,
                                    int wind_speed_kmh_x10, const char *weather_desc)
{
    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    s_snapshot.temperature_c_x10 = temperature_c_x10;
    s_snapshot.temperature_min_c_x10 = temperature_min_c_x10;
    s_snapshot.temperature_max_c_x10 = temperature_max_c_x10;
    s_snapshot.humidity_percent = humidity_percent;
    s_snapshot.wind_speed_kmh_x10 = wind_speed_kmh_x10;
    strlcpy(s_snapshot.weather_desc, weather_desc ? weather_desc : "", sizeof(s_snapshot.weather_desc));
    s_snapshot.weather_valid = true;
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);
}

static const char *dashboard_weather_code_to_text(int weather_code)
{
    switch (weather_code) {
    case 0:
        return "Ceu limpo";
    case 1:
    case 2:
    case 3:
        return "Parcialmente nublado";
    case 45:
    case 48:
        return "Nevoeiro";
    case 51:
    case 53:
    case 55:
        return "Garoa";
    case 56:
    case 57:
        return "Garoa gelada";
    case 61:
    case 63:
    case 65:
        return "Chuva";
    case 66:
    case 67:
        return "Chuva gelada";
    case 71:
    case 73:
    case 75:
        return "Neve";
    case 77:
        return "Graos de neve";
    case 80:
    case 81:
    case 82:
        return "Pancadas de chuva";
    case 85:
    case 86:
        return "Pancadas de neve";
    case 95:
        return "Trovoadas";
    case 96:
    case 99:
        return "Tempestade com granizo";
    default:
        return "Clima indisponivel";
    }
}

static int dashboard_parse_utc_offset_text(const char *offset_text)
{
    int hours = 0;
    int minutes = 0;
    int sign = 1;

    if (offset_text == NULL || offset_text[0] == '\0') {
        return 0;
    }

    if (offset_text[0] == '-') {
        sign = -1;
    }

    if (sscanf(offset_text + 1, "%d:%d", &hours, &minutes) != 2) {
        return 0;
    }

    return sign * ((hours * 3600) + (minutes * 60));
}

static void dashboard_extract_timezone_info(const cJSON *timezone_item, char *timezone_name,
                                            size_t timezone_name_size, int *utc_offset_seconds)
{
    const cJSON *id_item = NULL;
    const cJSON *utc_item = NULL;
    const cJSON *offset_item = NULL;

    if (timezone_name != NULL && timezone_name_size > 0) {
        timezone_name[0] = '\0';
    }
    if (utc_offset_seconds != NULL) {
        *utc_offset_seconds = 0;
    }

    if (cJSON_IsString(timezone_item)) {
        strlcpy(timezone_name, timezone_item->valuestring, timezone_name_size);
        return;
    }

    if (!cJSON_IsObject(timezone_item)) {
        return;
    }

    id_item = cJSON_GetObjectItemCaseSensitive((cJSON *)timezone_item, "id");
    utc_item = cJSON_GetObjectItemCaseSensitive((cJSON *)timezone_item, "utc");
    offset_item = cJSON_GetObjectItemCaseSensitive((cJSON *)timezone_item, "offset");

    if (cJSON_IsString(id_item)) {
        strlcpy(timezone_name, id_item->valuestring, timezone_name_size);
    }
    if (utc_offset_seconds == NULL) {
        return;
    }
    if (cJSON_IsNumber(offset_item)) {
        *utc_offset_seconds = offset_item->valueint;
    } else if (cJSON_IsString(offset_item)) {
        *utc_offset_seconds = dashboard_parse_utc_offset_text(offset_item->valuestring);
    } else if (cJSON_IsString(utc_item)) {
        *utc_offset_seconds = dashboard_parse_utc_offset_text(utc_item->valuestring);
    }
}

static esp_err_t dashboard_http_get(const char *url, size_t max_size, uint8_t **out_data, size_t *out_size)
{
    esp_http_client_handle_t client = NULL;
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = (int)APP_HTTP_TIMEOUT_MS,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "esp32s3-weather-dashboard/2.0",
    };
    uint8_t *buffer = NULL;
    size_t used = 0;
    size_t capacity = HTTP_INITIAL_CAPACITY;
    esp_err_t ret = ESP_FAIL;

    ESP_RETURN_ON_FALSE(url && out_data && out_size, ESP_ERR_INVALID_ARG, TAG, "Argumento invalido em dashboard_http_get");

    client = esp_http_client_init(&config);
    ESP_GOTO_ON_FALSE(client != NULL, ESP_ERR_NO_MEM, cleanup, TAG, "Falha ao criar cliente HTTP");
    ESP_GOTO_ON_ERROR(esp_http_client_open(client, 0), cleanup, TAG, "Falha ao abrir HTTP");

    {
        int content_length = esp_http_client_fetch_headers(client);

        if (content_length > 0 && (size_t)content_length > max_size) {
            ret = ESP_ERR_NO_MEM;
            ESP_LOGE(TAG, "Resposta maior que o limite configurado: %d bytes", content_length);
            goto cleanup;
        }
        if (content_length > 0) {
            capacity = (size_t)content_length + 1U;
        }
    }

    buffer = malloc(capacity);
    ESP_GOTO_ON_FALSE(buffer != NULL, ESP_ERR_NO_MEM, cleanup, TAG, "Falha ao alocar buffer HTTP");

    while (true) {
        if (used == capacity) {
            size_t new_capacity = capacity * 2U;
            uint8_t *new_buffer = NULL;

            if (new_capacity > max_size + 1U) {
                new_capacity = max_size + 1U;
            }
            ESP_GOTO_ON_FALSE(new_capacity > capacity, ESP_ERR_NO_MEM, cleanup, TAG, "Resposta HTTP excedeu o limite");
            new_buffer = realloc(buffer, new_capacity);
            ESP_GOTO_ON_FALSE(new_buffer != NULL, ESP_ERR_NO_MEM, cleanup, TAG, "Falha ao expandir buffer HTTP");
            buffer = new_buffer;
            capacity = new_capacity;
        }

        {
            int read = esp_http_client_read(client, (char *)&buffer[used], (int)(capacity - used - 1U));

            ESP_GOTO_ON_FALSE(read >= 0, ESP_FAIL, cleanup, TAG, "Falha ao ler payload HTTP");
            if (read == 0) {
                break;
            }
            used += (size_t)read;
            ESP_GOTO_ON_FALSE(used <= max_size, ESP_ERR_NO_MEM, cleanup, TAG, "Payload HTTP maior que o limite");
        }
    }

    buffer[used] = 0;
    ESP_GOTO_ON_FALSE(esp_http_client_get_status_code(client) == 200, ESP_FAIL, cleanup, TAG,
                      "HTTP status inesperado: %d", esp_http_client_get_status_code(client));

    *out_data = buffer;
    *out_size = used;
    buffer = NULL;
    ret = ESP_OK;

cleanup:
    if (client != NULL) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
    }
    free(buffer);
    return ret;
}

static esp_err_t dashboard_fetch_ip_location(void)
{
    static const char *url = "https://ipwho.is/";
    uint8_t *payload = NULL;
    size_t payload_size = 0;
    cJSON *root = NULL;
    cJSON *success = NULL;
    cJSON *city = NULL;
    cJSON *region = NULL;
    cJSON *country = NULL;
    cJSON *timezone = NULL;
    cJSON *latitude = NULL;
    cJSON *longitude = NULL;
    char timezone_name[48] = {0};
    int utc_offset_seconds = 0;
    esp_err_t ret = ESP_FAIL;

    dashboard_set_status("Obtendo localizacao da rede...");
    ESP_GOTO_ON_ERROR(dashboard_http_get(url, HTTP_JSON_MAX_SIZE, &payload, &payload_size), cleanup, TAG, "Falha ao baixar localizacao");

    root = cJSON_ParseWithLength((const char *)payload, payload_size);
    ESP_GOTO_ON_FALSE(root != NULL, ESP_ERR_INVALID_RESPONSE, cleanup, TAG, "JSON de localizacao invalido");

    success = cJSON_GetObjectItemCaseSensitive(root, "success");
    city = cJSON_GetObjectItemCaseSensitive(root, "city");
    region = cJSON_GetObjectItemCaseSensitive(root, "region");
    country = cJSON_GetObjectItemCaseSensitive(root, "country");
    timezone = cJSON_GetObjectItemCaseSensitive(root, "timezone");
    latitude = cJSON_GetObjectItemCaseSensitive(root, "latitude");
    longitude = cJSON_GetObjectItemCaseSensitive(root, "longitude");

    dashboard_extract_timezone_info(timezone, timezone_name, sizeof(timezone_name), &utc_offset_seconds);
    ESP_GOTO_ON_FALSE(cJSON_IsBool(success) && cJSON_IsTrue(success) &&
                      cJSON_IsString(city) && cJSON_IsString(country) &&
                      timezone_name[0] != '\0' &&
                      cJSON_IsNumber(latitude) && cJSON_IsNumber(longitude),
                      ESP_ERR_INVALID_RESPONSE, cleanup, TAG, "Campos obrigatorios da localizacao ausentes");

    dashboard_store_location(city->valuestring,
                             cJSON_IsString(region) ? region->valuestring : "",
                             country->valuestring,
                             timezone_name,
                             utc_offset_seconds,
                             latitude->valuedouble,
                             longitude->valuedouble,
                             false);
    dashboard_set_status("Localizacao baseada na rede.");
    ret = ESP_OK;

cleanup:
    cJSON_Delete(root);
    free(payload);
    return ret;
}

static esp_err_t dashboard_fetch_manual_location(void)
{
    char url[320];
    char encoded_city[96];
    uint8_t *payload = NULL;
    size_t payload_size = 0;
    cJSON *root = NULL;
    cJSON *results = NULL;
    esp_err_t ret = ESP_FAIL;
    char state_normalized[32];
    int result_count = 0;

    if (!dashboard_has_manual_location()) {
        return ESP_ERR_INVALID_STATE;
    }

    dashboard_url_encode_component(s_config.city, encoded_city, sizeof(encoded_city));
    snprintf(url, sizeof(url),
             "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=10&language=pt&format=json&countryCode=%s",
             encoded_city, APP_DEFAULT_COUNTRY_CODE);

    dashboard_normalize_ascii(s_config.state, state_normalized, sizeof(state_normalized));
    dashboard_set_status("Consultando cidade e estado configurados...");
    ESP_GOTO_ON_ERROR(dashboard_http_get(url, HTTP_JSON_MAX_SIZE, &payload, &payload_size), cleanup, TAG, "Falha ao buscar cidade");

    root = cJSON_ParseWithLength((const char *)payload, payload_size);
    ESP_GOTO_ON_FALSE(root != NULL, ESP_ERR_INVALID_RESPONSE, cleanup, TAG, "JSON de geocoding invalido");

    results = cJSON_GetObjectItemCaseSensitive(root, "results");
    ESP_GOTO_ON_FALSE(cJSON_IsArray(results), ESP_ERR_INVALID_RESPONSE, cleanup, TAG, "Resultados de geocoding ausentes");
    result_count = cJSON_GetArraySize(results);

    for (int i = 0; i < result_count; i++) {
        cJSON *item = cJSON_GetArrayItem(results, i);
        cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
        cJSON *admin1 = cJSON_GetObjectItemCaseSensitive(item, "admin1");
        cJSON *country = cJSON_GetObjectItemCaseSensitive(item, "country");
        cJSON *timezone = cJSON_GetObjectItemCaseSensitive(item, "timezone");
        cJSON *latitude = cJSON_GetObjectItemCaseSensitive(item, "latitude");
        cJSON *longitude = cJSON_GetObjectItemCaseSensitive(item, "longitude");
        char admin1_normalized[32];

        if (!cJSON_IsString(name) || !cJSON_IsString(admin1) || !cJSON_IsString(country) ||
            !cJSON_IsString(timezone) || !cJSON_IsNumber(latitude) || !cJSON_IsNumber(longitude)) {
            continue;
        }

        dashboard_normalize_ascii(admin1->valuestring, admin1_normalized, sizeof(admin1_normalized));
        if (strcmp(admin1_normalized, state_normalized) != 0) {
            continue;
        }

        dashboard_store_location(name->valuestring,
                                 admin1->valuestring,
                                 country->valuestring,
                                 timezone->valuestring,
                                 0,
                                 latitude->valuedouble,
                                 longitude->valuedouble,
                                 true);
        dashboard_set_status("Localizacao definida por cidade e estado.");
        ret = ESP_OK;
        goto cleanup;
    }

    ret = ESP_ERR_NOT_FOUND;
    dashboard_set_status("Cidade/estado nao encontrados, usando localizacao da rede.");

cleanup:
    cJSON_Delete(root);
    free(payload);
    return ret;
}

static esp_err_t dashboard_fetch_weather(double latitude, double longitude)
{
    char url[320];
    uint8_t *payload = NULL;
    size_t payload_size = 0;
    cJSON *root = NULL;
    cJSON *current = NULL;
    cJSON *daily = NULL;
    cJSON *temperature = NULL;
    cJSON *humidity = NULL;
    cJSON *wind = NULL;
    cJSON *weather_code = NULL;
    cJSON *temperature_max = NULL;
    cJSON *temperature_min = NULL;
    cJSON *temperature_max_item = NULL;
    cJSON *temperature_min_item = NULL;
    cJSON *timezone = NULL;
    cJSON *utc_offset_seconds = NULL;
    esp_err_t ret = ESP_FAIL;

    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%.5f&longitude=%.5f&current=temperature_2m,relative_humidity_2m,wind_speed_10m,weather_code&daily=temperature_2m_max,temperature_2m_min&forecast_days=1&timezone=auto",
             latitude, longitude);

    dashboard_set_status("Consultando clima...");
    ESP_GOTO_ON_ERROR(dashboard_http_get(url, HTTP_JSON_MAX_SIZE, &payload, &payload_size), cleanup, TAG, "Falha ao baixar clima");

    root = cJSON_ParseWithLength((const char *)payload, payload_size);
    ESP_GOTO_ON_FALSE(root != NULL, ESP_ERR_INVALID_RESPONSE, cleanup, TAG, "JSON de clima invalido");

    current = cJSON_GetObjectItemCaseSensitive(root, "current");
    daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    timezone = cJSON_GetObjectItemCaseSensitive(root, "timezone");
    utc_offset_seconds = cJSON_GetObjectItemCaseSensitive(root, "utc_offset_seconds");
    ESP_GOTO_ON_FALSE(cJSON_IsObject(current) && cJSON_IsObject(daily), ESP_ERR_INVALID_RESPONSE, cleanup, TAG, "Objetos de clima ausentes");

    temperature = cJSON_GetObjectItemCaseSensitive(current, "temperature_2m");
    humidity = cJSON_GetObjectItemCaseSensitive(current, "relative_humidity_2m");
    wind = cJSON_GetObjectItemCaseSensitive(current, "wind_speed_10m");
    weather_code = cJSON_GetObjectItemCaseSensitive(current, "weather_code");
    temperature_max = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_max");
    temperature_min = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_min");
    temperature_max_item = cJSON_IsArray(temperature_max) ? cJSON_GetArrayItem(temperature_max, 0) : NULL;
    temperature_min_item = cJSON_IsArray(temperature_min) ? cJSON_GetArrayItem(temperature_min, 0) : NULL;

    ESP_GOTO_ON_FALSE(cJSON_IsNumber(temperature) && cJSON_IsNumber(humidity) &&
                      cJSON_IsNumber(wind) && cJSON_IsNumber(weather_code) &&
                      cJSON_IsNumber(temperature_max_item) && cJSON_IsNumber(temperature_min_item),
                      ESP_ERR_INVALID_RESPONSE, cleanup, TAG, "Campos obrigatorios do clima ausentes");

    dashboard_store_weather((int)(temperature->valuedouble * 10.0),
                            (int)(temperature_min_item->valuedouble * 10.0),
                            (int)(temperature_max_item->valuedouble * 10.0),
                            humidity->valueint,
                            (int)(wind->valuedouble * 10.0),
                            dashboard_weather_code_to_text(weather_code->valueint));

    if (cJSON_IsString(timezone) && cJSON_IsNumber(utc_offset_seconds)) {
        xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
        strlcpy(s_snapshot.timezone, timezone->valuestring, sizeof(s_snapshot.timezone));
        s_snapshot.utc_offset_seconds = utc_offset_seconds->valueint;
        s_snapshot.revision++;
        xSemaphoreGive(s_snapshot_mutex);
    }

    dashboard_set_status("Clima atualizado.");
    ret = ESP_OK;

cleanup:
    cJSON_Delete(root);
    free(payload);
    return ret;
}

static esp_err_t dashboard_sync_time(void)
{
    const esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(APP_NTP_SERVER);
    esp_err_t ret = ESP_FAIL;

    dashboard_set_status("Sincronizando horario...");
    ESP_GOTO_ON_ERROR(esp_netif_sntp_init(&config), cleanup, TAG, "Falha ao iniciar SNTP");
    ESP_GOTO_ON_ERROR(esp_netif_sntp_sync_wait(pdMS_TO_TICKS(APP_SNTP_SYNC_TIMEOUT_MS)), cleanup, TAG, "Timeout no SNTP");

    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    s_snapshot.time_synced = true;
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);
    dashboard_set_status("Horario sincronizado.");
    ret = ESP_OK;

cleanup:
    esp_netif_sntp_deinit();
    return ret;
}

static void dashboard_wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        dashboard_set_status("Conectando ao Wi-Fi...");
        esp_wifi_connect();
        return;
    }

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disconnected = (wifi_event_sta_disconnected_t *)event_data;

        xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
        s_snapshot.wifi_connected = false;
        s_snapshot.time_synced = false;
        s_snapshot.ip_address[0] = '\0';
        s_snapshot.revision++;
        xSemaphoreGive(s_snapshot_mutex);

        if (s_snapshot.provisioning_mode) {
            return;
        }

        s_disconnect_count++;
        ESP_LOGW(TAG, "Wi-Fi desconectado. reason=%d retry=%u", disconnected ? disconnected->reason : -1, (unsigned)s_disconnect_count);
        if (s_disconnect_count >= DASHBOARD_WIFI_MAX_RETRY) {
            s_request_provisioning_mode = true;
            dashboard_set_status("Falha ao conectar. Entrando em modo de configuracao...");
            return;
        }

        dashboard_set_status("Wi-Fi desconectado, tentando reconectar...");
        esp_wifi_connect();
        return;
    }

    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        char ip_text[16];

        snprintf(ip_text, sizeof(ip_text), IPSTR, IP2STR(&event->ip_info.ip));
        s_disconnect_count = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
        s_snapshot.wifi_connected = true;
        s_snapshot.provisioning_mode = false;
        strlcpy(s_snapshot.ip_address, ip_text, sizeof(s_snapshot.ip_address));
        s_snapshot.revision++;
        xSemaphoreGive(s_snapshot_mutex);
        dashboard_set_status("Wi-Fi conectado.");
    }
}

static esp_err_t dashboard_http_root_get_handler(httpd_req_t *req)
{
    const char *mode_text = s_snapshot.provisioning_mode ? "Provisionamento local" : "Station";
    const char *ip_text = s_snapshot.ip_address[0] ? s_snapshot.ip_address : "192.168.4.1";
    char *html = dashboard_build_config_page(mode_text, ip_text, s_config.wifi_ssid, s_config.city, s_config.state);

    ESP_RETURN_ON_FALSE(html != NULL, ESP_ERR_NO_MEM, TAG, "Falha ao montar pagina HTML");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, html);
    free(html);
    return ESP_OK;
}

static void dashboard_form_get_value(const char *body, const char *key, char *out, size_t out_size)
{
    const char *match = strstr(body, key);

    if (out_size == 0) {
        return;
    }
    out[0] = '\0';

    if (match == NULL || (match != body && match[-1] != '&') || match[strlen(key)] != '=') {
        return;
    }

    match += strlen(key) + 1U;
    {
        size_t len = strcspn(match, "&");

        if (len >= out_size) {
            len = out_size - 1U;
        }
        memcpy(out, match, len);
        out[len] = '\0';
        dashboard_url_decode(out);
    }
}

static esp_err_t dashboard_http_save_post_handler(httpd_req_t *req)
{
    char body[HTTP_FORM_MAX_SIZE];
    int remaining = req->content_len;
    int received_total = 0;
    dashboard_config_t new_config = {0};

    ESP_RETURN_ON_FALSE(remaining > 0 && remaining < (int)sizeof(body), ESP_ERR_INVALID_SIZE, TAG, "Formulario muito grande");

    while (remaining > 0) {
        int received = httpd_req_recv(req, body + received_total, remaining);

        if (received <= 0) {
            return ESP_FAIL;
        }
        remaining -= received;
        received_total += received;
    }
    body[received_total] = '\0';

    dashboard_form_get_value(body, "ssid", new_config.wifi_ssid, sizeof(new_config.wifi_ssid));
    dashboard_form_get_value(body, "password", new_config.wifi_password, sizeof(new_config.wifi_password));
    dashboard_form_get_value(body, "city", new_config.city, sizeof(new_config.city));
    dashboard_form_get_value(body, "state", new_config.state, sizeof(new_config.state));

    if (new_config.wifi_ssid[0] == '\0') {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "SSID obrigatorio.");
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(dashboard_save_config(&new_config), TAG, "Falha ao salvar configuracao recebida");
    dashboard_set_status("Configuracao salva. Reiniciando...");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req,
                       "<html><body style='font-family:Arial;padding:24px'>"
                       "<h2>Configuracao salva</h2>"
                       "<p>A placa vai reiniciar e tentar conectar usando os novos dados.</p>"
                       "</body></html>");
    dashboard_schedule_restart();
    return ESP_OK;
}

static esp_err_t dashboard_http_server_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    static const httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = dashboard_http_root_get_handler,
        .user_ctx = NULL,
    };
    static const httpd_uri_t save_uri = {
        .uri = "/save",
        .method = HTTP_POST,
        .handler = dashboard_http_save_post_handler,
        .user_ctx = NULL,
    };

    if (s_http_server != NULL) {
        return ESP_OK;
    }

    config.max_uri_handlers = 6;
    config.stack_size = 6144;
    ESP_RETURN_ON_ERROR(httpd_start(&s_http_server, &config), TAG, "Falha ao iniciar servidor HTTP");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_http_server, &root_uri), TAG, "Falha ao registrar rota /");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_http_server, &save_uri), TAG, "Falha ao registrar rota /save");
    return ESP_OK;
}

static esp_err_t dashboard_mdns_start(void)
{
    if (s_mdns_started) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(mdns_init(), TAG, "Falha ao iniciar mDNS");
    ESP_RETURN_ON_ERROR(mdns_hostname_set(APP_MDNS_HOSTNAME), TAG, "Falha ao definir hostname mDNS");
    ESP_RETURN_ON_ERROR(mdns_instance_name_set(APP_MDNS_INSTANCE_NAME), TAG, "Falha ao definir instance mDNS");
    ESP_RETURN_ON_ERROR(mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0), TAG, "Falha ao anunciar servico HTTP no mDNS");
    s_mdns_started = true;
    return ESP_OK;
}

static esp_err_t dashboard_wifi_stack_init(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t loop_err;

    if (s_wifi_stack_initialized) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "Falha ao iniciar esp_netif");
    loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        return loop_err;
    }

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_FALSE(s_sta_netif != NULL && s_ap_netif != NULL, ESP_FAIL, TAG, "Falha ao criar netifs padrao");

    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "Falha ao iniciar driver Wi-Fi");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &dashboard_wifi_event_handler, NULL), TAG, "Falha ao registrar evento Wi-Fi");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &dashboard_wifi_event_handler, NULL), TAG, "Falha ao registrar evento IP");
    s_wifi_stack_initialized = true;
    return ESP_OK;
}

static esp_err_t dashboard_start_provisioning_mode(void)
{
    wifi_config_t ap_config = {0};

    strlcpy((char *)ap_config.ap.ssid, APP_PROVISION_AP_SSID, sizeof(ap_config.ap.ssid));
    strlcpy((char *)ap_config.ap.password, APP_PROVISION_AP_PASSWORD, sizeof(ap_config.ap.password));
    ap_config.ap.ssid_len = (uint8_t)strlen(APP_PROVISION_AP_SSID);
    ap_config.ap.channel = APP_PROVISION_AP_CHANNEL;
    ap_config.ap.max_connection = 4;
    ap_config.ap.authmode = (APP_PROVISION_AP_PASSWORD[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    esp_wifi_stop();
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "Falha ao configurar modo AP");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap_config), TAG, "Falha ao configurar AP");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Falha ao iniciar AP de provisionamento");
    ESP_RETURN_ON_ERROR(dashboard_http_server_start(), TAG, "Falha ao iniciar servidor local");
    ESP_RETURN_ON_ERROR(dashboard_mdns_start(), TAG, "Falha ao iniciar mDNS");

    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    dashboard_set_network_state(true, "192.168.4.1");
    dashboard_set_status("Abra 192.168.4.1 para configurar o Wi-Fi.");
    s_request_provisioning_mode = false;
    return ESP_OK;
}

static esp_err_t dashboard_start_station_mode(void)
{
    wifi_config_t sta_config = {0};

    ESP_RETURN_ON_FALSE(dashboard_has_saved_wifi_credentials(), ESP_ERR_INVALID_STATE, TAG, "SSID salvo ausente");

    strlcpy((char *)sta_config.sta.ssid, s_config.wifi_ssid, sizeof(sta_config.sta.ssid));
    strlcpy((char *)sta_config.sta.password, s_config.wifi_password, sizeof(sta_config.sta.password));
    sta_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    sta_config.sta.pmf_cfg.capable = true;
    sta_config.sta.pmf_cfg.required = false;

    esp_wifi_stop();
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "Falha ao configurar modo station");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &sta_config), TAG, "Falha ao configurar credenciais");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Falha ao iniciar station");
    ESP_RETURN_ON_ERROR(dashboard_http_server_start(), TAG, "Falha ao iniciar servidor HTTP local");
    ESP_RETURN_ON_ERROR(dashboard_mdns_start(), TAG, "Falha ao iniciar mDNS");

    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    s_snapshot.provisioning_mode = false;
    s_snapshot.wifi_connected = false;
    s_snapshot.ip_address[0] = '\0';
    s_snapshot.revision++;
    xSemaphoreGive(s_snapshot_mutex);
    dashboard_set_status("Conectando ao Wi-Fi salvo...");
    return ESP_OK;
}

static esp_err_t dashboard_resolve_location(void)
{
    if (dashboard_has_manual_location() && dashboard_fetch_manual_location() == ESP_OK) {
        return ESP_OK;
    }

    return dashboard_fetch_ip_location();
}

static void dashboard_service_task(void *arg)
{
    bool time_synced = false;
    TickType_t last_location_tick = 0;
    TickType_t last_weather_tick = 0;

    (void)arg;

    if (dashboard_wifi_stack_init() != ESP_OK) {
        dashboard_set_status("Falha ao iniciar pilha de rede.");
        vTaskDelete(NULL);
        return;
    }
    if (dashboard_load_config() != ESP_OK) {
        dashboard_set_status("Falha ao carregar configuracao.");
        vTaskDelete(NULL);
        return;
    }

    if (dashboard_has_saved_wifi_credentials()) {
        if (dashboard_start_station_mode() != ESP_OK) {
            dashboard_start_provisioning_mode();
        }
    } else {
        dashboard_start_provisioning_mode();
    }

    while (true) {
        dashboard_snapshot_t snapshot = {0};
        TickType_t now = xTaskGetTickCount();
        EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT, pdFALSE, pdFALSE,
                                               pdMS_TO_TICKS(DASHBOARD_POLL_PERIOD_MS));

        if (s_request_provisioning_mode) {
            dashboard_start_provisioning_mode();
            time_synced = false;
            last_location_tick = 0;
            last_weather_tick = 0;
            vTaskDelay(pdMS_TO_TICKS(DASHBOARD_TASK_IDLE_MS));
            continue;
        }

        dashboard_service_get_snapshot(&snapshot);
        if (snapshot.provisioning_mode || (bits & WIFI_CONNECTED_BIT) == 0) {
            vTaskDelay(pdMS_TO_TICKS(DASHBOARD_TASK_IDLE_MS));
            continue;
        }

        if (!time_synced) {
            time_synced = (dashboard_sync_time() == ESP_OK);
        }

        if (last_location_tick == 0 || (now - last_location_tick) >= pdMS_TO_TICKS(APP_LOCATION_REFRESH_PERIOD_MS)) {
            if (dashboard_resolve_location() == ESP_OK) {
                last_location_tick = now;
                last_weather_tick = 0;
            }
        }

        dashboard_service_get_snapshot(&snapshot);
        if (snapshot.location_valid &&
            (last_weather_tick == 0 || (now - last_weather_tick) >= pdMS_TO_TICKS(APP_WEATHER_UPDATE_PERIOD_MS))) {
            if (dashboard_fetch_weather(snapshot.latitude, snapshot.longitude) == ESP_OK) {
                last_weather_tick = now;
            } else if (last_weather_tick == 0) {
                last_weather_tick = now - pdMS_TO_TICKS(APP_WEATHER_UPDATE_PERIOD_MS) + pdMS_TO_TICKS(APP_WEATHER_RETRY_PERIOD_MS);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(DASHBOARD_TASK_IDLE_MS));
    }
}

esp_err_t dashboard_service_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    s_wifi_event_group = xEventGroupCreate();
    s_snapshot_mutex = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_wifi_event_group != NULL && s_snapshot_mutex != NULL, ESP_ERR_NO_MEM, TAG,
                        "Falha ao criar estruturas de sincronizacao");

    memset(&s_snapshot, 0, sizeof(s_snapshot));
    dashboard_set_status("Inicializando conectividade...");

    ESP_RETURN_ON_FALSE(xTaskCreate(dashboard_service_task, "dashboard_net", 9216, NULL, 4, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "Falha ao criar task de dashboard");
    s_started = true;
    return ESP_OK;
}

void dashboard_service_get_snapshot(dashboard_snapshot_t *out_snapshot)
{
    if (!out_snapshot || !s_snapshot_mutex) {
        return;
    }

    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    *out_snapshot = s_snapshot;
    xSemaphoreGive(s_snapshot_mutex);
}
