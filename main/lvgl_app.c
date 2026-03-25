/**
 * @file lvgl_app.c
 * @brief Implementação da integração do LVGL com display, touch e dashboard online.
 */

#include "lvgl_app.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "dashboard_service.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "draw/sw/lv_draw_sw_utils.h"
#include "lvgl.h"
#include "st7796_port.h"

/** @brief Tag de log do módulo LVGL. */
static const char *TAG = "lvgl_app";

/** @brief Período do tick do LVGL em milissegundos. */
#define LVGL_TICK_PERIOD_MS     (2U)

/** @brief Período máximo do loop do handler do LVGL em milissegundos. */
#define LVGL_TASK_PERIOD_MS     (5U)

/** @brief Período do timer de atualização visual do dashboard. */
#define DASHBOARD_UI_REFRESH_MS (1000U)

/** @brief Duração da splash screen antes da transição para o dashboard. */
#define LVGL_SPLASH_DURATION_MS (1800U)

/** @brief Duração da animação de troca entre telas. */
#define LVGL_SCREEN_FADE_MS     (650U)

/** @brief Handle global do LCD usado pelos callbacks do LVGL. */
static st7796_handle_t s_lcd = NULL;

/** @brief Handle global do touch usado pelos callbacks do LVGL. */
static ft6336u_handle_t s_touch = NULL;

/** @brief Timer periódico que alimenta o tick interno do LVGL. */
static esp_timer_handle_t s_lvgl_tick_timer = NULL;

/** @brief Último revision processado da camada de dados. */
static uint32_t s_last_snapshot_revision = UINT32_MAX;

/** @brief Objeto raiz da tela principal. */
static lv_obj_t *s_screen;

/** @brief Objeto raiz da splash screen de inicialização. */
static lv_obj_t *s_splash_screen;

/** @brief Objeto raiz da tela de provisionamento/conexão. */
static lv_obj_t *s_connect_screen;

/** @brief Label de cidade e região. */
static lv_obj_t *s_location_label;

/** @brief Label do horário local. */
static lv_obj_t *s_time_label;

/** @brief Label da data local. */
static lv_obj_t *s_date_label;

/** @brief Label de status da conectividade. */
static lv_obj_t *s_status_label;

/** @brief Label com descrição textual do clima. */
static lv_obj_t *s_weather_label;

/** @brief Label com temperatura atual. */
static lv_obj_t *s_temp_label;

/** @brief Label com mínima e máxima do dia. */
static lv_obj_t *s_temp_range_label;

/** @brief Label de umidade. */
static lv_obj_t *s_humidity_label;

/** @brief Label de vento. */
static lv_obj_t *s_wind_label;

/** @brief Label de coordenadas aproximadas. */
static lv_obj_t *s_coord_label;

/** @brief Badge de estado do Wi-Fi. */
static lv_obj_t *s_wifi_badge;

/** @brief Label do país e fuso horário. */
static lv_obj_t *s_meta_label;

/** @brief Label do estado dos serviços online. */
static lv_obj_t *s_sync_label;

/** @brief Label de resumo da conectividade. */
static lv_obj_t *s_network_label;

/** @brief Label fixa para a seção de localização e fuso. */
static lv_obj_t *s_meta_caption;

/** @brief Label fixa para a seção de sincronização. */
static lv_obj_t *s_sync_caption;

/** @brief Label fixa para a seção de conectividade. */
static lv_obj_t *s_network_caption;

/** @brief Label principal da tela de conexão. */
static lv_obj_t *s_connect_title_label;

/** @brief Label de instrução da tela de conexão. */
static lv_obj_t *s_connect_hint_label;

/** @brief Label de IP/URL da tela de conexão. */
static lv_obj_t *s_connect_ip_label;

/** @brief Label de status detalhado da tela de conexão. */
static lv_obj_t *s_connect_status_label;

/**
 * @brief Callback periódica que incrementa o tick interno do LVGL.
 *
 * @param[in] arg Contexto não utilizado.
 */
static void lvgl_tick_cb(void *arg)
{
    (void)arg;
    lv_tick_inc(LVGL_TICK_PERIOD_MS);
}

/**
 * @brief Converte alguns caracteres UTF-8 comuns para ASCII simples para evitar quadrados na fonte atual.
 *
 * @param[in] input Texto UTF-8 de entrada.
 * @param[out] output Buffer ASCII de saída.
 * @param[in] output_size Tamanho do buffer de saída.
 */
static void lvgl_normalize_utf8_to_ascii(const char *input, char *output, size_t output_size)
{
    size_t out = 0;
    size_t i = 0;

    if (output_size == 0) {
        return;
    }

    while (input != NULL && input[i] != '\0' && out + 1 < output_size) {
        const unsigned char c = (unsigned char)input[i];

        if (c < 0x80) {
            output[out++] = (char)c;
            i++;
            continue;
        }

        if (c == 0xC3 && input[i + 1] != '\0') {
            const unsigned char next = (unsigned char)input[i + 1];
            char repl = '?';

            switch (next) {
            case 0x80:
            case 0x81:
            case 0x82:
            case 0x83:
            case 0x84:
            case 0x85:
                repl = 'A';
                break;
            case 0x87:
                repl = 'C';
                break;
            case 0x88:
            case 0x89:
            case 0x8A:
            case 0x8B:
                repl = 'E';
                break;
            case 0x8D:
            case 0x8E:
            case 0x8F:
                repl = 'I';
                break;
            case 0x91:
                repl = 'N';
                break;
            case 0x92:
            case 0x93:
            case 0x94:
            case 0x95:
            case 0x96:
                repl = 'O';
                break;
            case 0x99:
            case 0x9A:
            case 0x9B:
            case 0x9C:
                repl = 'U';
                break;
            case 0xA0:
            case 0xA1:
            case 0xA2:
            case 0xA3:
            case 0xA4:
            case 0xA5:
                repl = 'a';
                break;
            case 0xA7:
                repl = 'c';
                break;
            case 0xA8:
            case 0xA9:
            case 0xAA:
            case 0xAB:
                repl = 'e';
                break;
            case 0xAD:
            case 0xAE:
            case 0xAF:
                repl = 'i';
                break;
            case 0xB1:
                repl = 'n';
                break;
            case 0xB2:
            case 0xB3:
            case 0xB4:
            case 0xB5:
            case 0xB6:
                repl = 'o';
                break;
            case 0xB9:
            case 0xBA:
            case 0xBB:
            case 0xBC:
                repl = 'u';
                break;
            default:
                repl = '?';
                break;
            }

            output[out++] = repl;
            i += 2;
            continue;
        }

        output[out++] = '?';
        i++;
    }

    output[out] = '\0';
}

/**
 * @brief Callback de leitura do touch para o LVGL.
 *
 * @param[in] indev Dispositivo de entrada do LVGL.
 * @param[out] data Estrutura preenchida com o estado do toque.
 */
static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    ft6336u_touch_data_t touch_data = {0};
    (void)indev;

    if (!s_touch || ft6336u_read_touch_data(s_touch, &touch_data) != ESP_OK || touch_data.touch_count == 0 || !touch_data.points[0].pressed) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    data->state = LV_INDEV_STATE_PRESSED;
    data->point.x = (int16_t)touch_data.points[0].x;
    data->point.y = (int16_t)touch_data.points[0].y;
}

/**
 * @brief Callback de flush do LVGL para enviar uma área renderizada ao ST7796.
 *
 * @param[in] display Display do LVGL que solicitou o flush.
 * @param[in] area Área retangular atualizada.
 * @param[in] px_map Buffer de pixels RGB565 produzido pelo LVGL.
 */
static void lvgl_flush_cb(lv_display_t *display, const lv_area_t *area, uint8_t *px_map)
{
    const uint16_t x_start = (uint16_t)area->x1;
    const uint16_t y_start = (uint16_t)area->y1;
    const uint16_t x_end = (uint16_t)(area->x2 + 1);
    const uint16_t y_end = (uint16_t)(area->y2 + 1);

#if ST7796_LVGL_SWAP_BYTES
    const uint32_t pixel_count = (uint32_t)((x_end - x_start) * (y_end - y_start));
    lv_draw_sw_rgb565_swap(px_map, pixel_count);
#endif
    ESP_ERROR_CHECK(st7796_draw_bitmap_blocking(s_lcd, x_start, y_start, x_end, y_end, px_map));
    lv_display_flush_ready(display);
}

/**
 * @brief Cria um cartão visual reutilizável com bordas arredondadas.
 *
 * @param[in] parent Pai do objeto.
 * @param[in] width Largura do cartão.
 * @param[in] height Altura do cartão.
 *
 * @return Objeto criado.
 */
static lv_obj_t *lvgl_create_card(lv_obj_t *parent, int32_t width, int32_t height)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, width, height);
    lv_obj_set_style_radius(card, 24, LV_PART_MAIN);
    lv_obj_set_style_bg_color(card, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(card, lv_color_hex(0xF2F9FF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(card, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(card, lv_color_hex(0xD6E7F5), LV_PART_MAIN);
    lv_obj_set_style_shadow_width(card, 20, LV_PART_MAIN);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0xC7DAEA), LV_PART_MAIN);
    lv_obj_set_style_shadow_opa(card, LV_OPA_20, LV_PART_MAIN);
    lv_obj_set_style_pad_all(card, 16, LV_PART_MAIN);
    return card;
}

/**
 * @brief Cria um pequeno rótulo de seção com visual de pill.
 *
 * @param[in] parent Pai do objeto.
 * @param[in] text Texto da seção.
 *
 * @return Objeto criado.
 */
static lv_obj_t *lvgl_create_section_pill(lv_obj_t *parent, const char *text)
{
    lv_obj_t *pill = lv_obj_create(parent);
    lv_obj_t *label = NULL;

    lv_obj_remove_style_all(pill);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(pill, lv_color_hex(0xEDF6FD), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(pill, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(pill, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(pill, 2, LV_PART_MAIN);
    lv_obj_set_style_border_width(pill, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(pill, lv_color_hex(0xD2E6F6), LV_PART_MAIN);

    label = lv_label_create(pill);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex(0x315B7A), LV_PART_MAIN);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(label, 1, LV_PART_MAIN);
    lv_obj_center(label);

    return pill;
}

/**
 * @brief Formata o horário local atual em duas strings curtas.
 *
 * @param[out] out_time Texto do horário `HH:MM`.
 * @param[in] out_time_size Tamanho do buffer de horário.
 * @param[out] out_date Texto da data local.
 * @param[in] out_date_size Tamanho do buffer de data.
 */
static void lvgl_format_local_time(const dashboard_snapshot_t *snapshot,
                                   char *out_time, size_t out_time_size,
                                   char *out_date, size_t out_date_size)
{
    time_t now = time(NULL);
    struct tm local_time = {0};

    if (snapshot != NULL && snapshot->location_valid) {
        now += snapshot->utc_offset_seconds;
    }

    if (now <= 1000 || gmtime_r(&now, &local_time) == NULL) {
        strlcpy(out_time, "--:--", out_time_size);
        strlcpy(out_date, "Aguardando sincronizacao", out_date_size);
        return;
    }

    strftime(out_time, out_time_size, "%H:%M", &local_time);
    strftime(out_date, out_date_size, "%d/%m/%Y  %a", &local_time);
}

/**
 * @brief Atualiza os widgets com base no snapshot do serviço.
 *
 * @param[in] timer Timer do LVGL.
 */
static void lvgl_dashboard_refresh_cb(lv_timer_t *timer)
{
    dashboard_snapshot_t snapshot = {0};
    char time_text[16];
    char date_text[40];
    char temp_text[24];
    char temp_range_text[40];
    char humidity_text[24];
    char wind_text[24];
    char coord_text[48];
    char location_text[72];
    char weather_text[64];
    char status_text[96];
    char meta_text[96];
    char sync_text[96];
    char network_text[96];
    lv_color_t wifi_color = lv_color_hex(0xD97706);

    (void)timer;

    dashboard_service_get_snapshot(&snapshot);

    if (snapshot.provisioning_mode || !snapshot.wifi_connected) {
        if (lv_screen_active() != s_connect_screen && s_connect_screen != NULL) {
            lv_screen_load_anim(s_connect_screen, LV_SCR_LOAD_ANIM_FADE_IN, 220, 0, false);
        }

        lv_label_set_text(s_connect_title_label, snapshot.provisioning_mode ? "Configure o Wi-Fi" : "Conectando a rede");
        lv_label_set_text(s_connect_hint_label,
                          snapshot.provisioning_mode
                              ? "Conecte-se ao Wi-Fi da placa e abra o endereco abaixo para salvar SSID, senha, estado e cidade."
                              : "A placa ja tem credenciais salvas e esta tentando entrar na rede configurada.");
        snprintf(network_text, sizeof(network_text), "Acesso: %s",
                 snapshot.ip_address[0] ? snapshot.ip_address : "192.168.4.1");
        lv_label_set_text(s_connect_ip_label, network_text);
        lvgl_normalize_utf8_to_ascii(snapshot.status[0] ? snapshot.status : "Aguardando conectividade...", status_text, sizeof(status_text));
        lv_label_set_text(s_connect_status_label, status_text);
        return;
    }

    if (lv_screen_active() != s_screen && s_screen != NULL) {
        lv_screen_load_anim(s_screen, LV_SCR_LOAD_ANIM_FADE_IN, 260, 0, false);
    }

    lvgl_format_local_time(&snapshot, time_text, sizeof(time_text), date_text, sizeof(date_text));

    lv_label_set_text(s_time_label, time_text);
    lv_label_set_text(s_date_label, date_text);
    lvgl_normalize_utf8_to_ascii(snapshot.status[0] ? snapshot.status : "Aguardando rede...", status_text, sizeof(status_text));
    lv_label_set_text(s_status_label, status_text);

    if (snapshot.location_valid) {
        snprintf(location_text, sizeof(location_text), "%s, %s",
                 snapshot.city[0] ? snapshot.city : "Localizacao",
                 snapshot.region[0] ? snapshot.region : snapshot.country);
        lvgl_normalize_utf8_to_ascii(location_text, location_text, sizeof(location_text));
        lv_label_set_text(s_location_label, location_text);
        snprintf(coord_text, sizeof(coord_text), "Lat %.3f  Lon %.3f", snapshot.latitude, snapshot.longitude);
        lv_label_set_text(s_coord_label, coord_text);
    } else {
        lv_label_set_text(s_location_label, "Localizacao pendente");
        lv_label_set_text(s_coord_label, "Latitude e longitude indisponiveis");
    }

    if (snapshot.weather_valid) {
        snprintf(temp_text, sizeof(temp_text), "%d.%d C", snapshot.temperature_c_x10 / 10, abs(snapshot.temperature_c_x10 % 10));
        snprintf(temp_range_text, sizeof(temp_range_text), "Min %d.%d C  Max %d.%d C",
                 snapshot.temperature_min_c_x10 / 10, abs(snapshot.temperature_min_c_x10 % 10),
                 snapshot.temperature_max_c_x10 / 10, abs(snapshot.temperature_max_c_x10 % 10));
        snprintf(humidity_text, sizeof(humidity_text), "Umidade %d%%", snapshot.humidity_percent);
        snprintf(wind_text, sizeof(wind_text), "Vento %d.%d km/h", snapshot.wind_speed_kmh_x10 / 10, abs(snapshot.wind_speed_kmh_x10 % 10));

        lv_label_set_text(s_temp_label, temp_text);
        lv_label_set_text(s_temp_range_label, temp_range_text);
        lvgl_normalize_utf8_to_ascii(snapshot.weather_desc, weather_text, sizeof(weather_text));
        lv_label_set_text(s_weather_label, weather_text);
        lv_label_set_text(s_humidity_label, humidity_text);
        lv_label_set_text(s_wind_label, wind_text);
    } else {
        lv_label_set_text(s_temp_label, "--.- C");
        lv_label_set_text(s_temp_range_label, "Min --.- C  Max --.- C");
        lv_label_set_text(s_weather_label, "Consultando clima...");
        lv_label_set_text(s_humidity_label, "Umidade --%");
        lv_label_set_text(s_wind_label, "Vento --.- km/h");
    }

    if (snapshot.wifi_connected) {
        wifi_color = lv_color_hex(0x16A34A);
    }
    lv_obj_set_style_bg_color(s_wifi_badge, wifi_color, LV_PART_MAIN);

    snprintf(meta_text, sizeof(meta_text), "%s  |  %s",
             snapshot.country[0] ? snapshot.country : "Pais pendente",
             snapshot.timezone[0] ? snapshot.timezone : "Timezone pendente");
    lvgl_normalize_utf8_to_ascii(meta_text, meta_text, sizeof(meta_text));
    lv_label_set_text(s_meta_label, meta_text);

    snprintf(sync_text, sizeof(sync_text), "Horario %s  |  Localizacao %s  |  Clima %s",
             snapshot.time_synced ? "OK" : "--",
             snapshot.location_valid ? "OK" : "--",
             snapshot.weather_valid ? "OK" : "--");
    lv_label_set_text(s_sync_label, sync_text);

    snprintf(network_text, sizeof(network_text), "Wi-Fi %s  |  Acesso %s  |  Origem %s",
             snapshot.wifi_connected ? "conectado" : (snapshot.provisioning_mode ? "config" : "offline"),
             snapshot.ip_address[0] ? snapshot.ip_address : "192.168.4.1",
             snapshot.custom_location_used ? "cidade/estado" : "rede");
    lv_label_set_text(s_network_label, network_text);

    s_last_snapshot_revision = snapshot.revision;
}

/**
 * @brief Cria a splash screen inicial com visual de boas-vindas.
 */
static void lvgl_create_splash_ui(void)
{
    lv_obj_t *panel = NULL;
    lv_obj_t *title = NULL;
    lv_obj_t *subtitle = NULL;
    lv_obj_t *badge = NULL;
    lv_obj_t *hint = NULL;

    s_splash_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_splash_screen);
    lv_obj_set_style_bg_color(s_splash_screen, lv_color_hex(0xF6FBFF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(s_splash_screen, lv_color_hex(0xDDEEFF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(s_splash_screen, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_splash_screen, LV_OPA_COVER, LV_PART_MAIN);

    panel = lv_obj_create(s_splash_screen);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, 252, 220);
    lv_obj_set_style_radius(panel, 30, LV_PART_MAIN);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(panel, lv_color_hex(0xEEF7FF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(panel, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_set_style_border_width(panel, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(panel, lv_color_hex(0xD5E6F5), LV_PART_MAIN);
    lv_obj_set_style_shadow_width(panel, 24, LV_PART_MAIN);
    lv_obj_set_style_shadow_color(panel, lv_color_hex(0xBCD6EA), LV_PART_MAIN);
    lv_obj_set_style_shadow_opa(panel, LV_OPA_30, LV_PART_MAIN);
    lv_obj_center(panel);

    badge = lv_obj_create(panel);
    lv_obj_remove_style_all(badge);
    lv_obj_set_size(badge, 66, 66);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(badge, lv_color_hex(0x1F6FA8), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(badge, lv_color_hex(0x5DB3E5), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(badge, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_align(badge, LV_ALIGN_TOP_MID, 0, 24);

    title = lv_label_create(panel);
    lv_label_set_text(title, "Live Weather Desk");
    lv_obj_set_style_text_color(title, lv_color_hex(0x163B59), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_22, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 90);

    subtitle = lv_label_create(panel);
    lv_label_set_text(subtitle, "ESP32-S3  |  ST7796  |  FT6336U");
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x4D789A), LV_PART_MAIN);
    lv_obj_set_style_text_font(subtitle, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(subtitle, title, LV_ALIGN_OUT_BOTTOM_MID, 0, 0);

    hint = lv_label_create(panel);
    lv_label_set_text(hint, "Preparando painel e dados online...");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x6B94B5), LV_PART_MAIN);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -15);

    lv_screen_load(s_splash_screen);
}

/**
 * @brief Cria a tela intermediária usada durante provisionamento e conexão Wi-Fi.
 */
static void lvgl_create_connect_ui(void)
{
    lv_obj_t *panel = NULL;
    lv_obj_t *caption = NULL;

    s_connect_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_connect_screen);
    lv_obj_set_style_bg_color(s_connect_screen, lv_color_hex(0xF7FBFF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(s_connect_screen, lv_color_hex(0xE6F2FB), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(s_connect_screen, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_connect_screen, LV_OPA_COVER, LV_PART_MAIN);

    panel = lvgl_create_card(s_connect_screen, 284, 250);
    lv_obj_center(panel);

    caption = lv_label_create(panel);
    lv_label_set_text(caption, "Conectividade");
    lv_obj_set_style_text_color(caption, lv_color_hex(0x5F87A8), LV_PART_MAIN);
    lv_obj_set_style_text_font(caption, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(caption, LV_ALIGN_TOP_LEFT, 0, 0);

    s_connect_title_label = lv_label_create(panel);
    lv_label_set_text(s_connect_title_label, "Preparando rede...");
    lv_obj_set_width(s_connect_title_label, 248);
    lv_obj_set_style_text_color(s_connect_title_label, lv_color_hex(0x163B59), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_connect_title_label, &lv_font_montserrat_22, LV_PART_MAIN);
    lv_obj_align(caption, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_align_to(s_connect_title_label, caption, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 8);

    s_connect_hint_label = lv_label_create(panel);
    lv_label_set_text(s_connect_hint_label, "Aguarde enquanto a placa prepara o modo de conexao.");
    lv_obj_set_width(s_connect_hint_label, 248);
    lv_obj_set_style_text_color(s_connect_hint_label, lv_color_hex(0x355D7B), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_connect_hint_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(s_connect_hint_label, s_connect_title_label, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 16);

    s_connect_ip_label = lv_label_create(panel);
    lv_label_set_text(s_connect_ip_label, "Acesso: 192.168.4.1");
    lv_obj_set_width(s_connect_ip_label, 248);
    lv_obj_set_style_text_color(s_connect_ip_label, lv_color_hex(0x1F6FA8), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_connect_ip_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(s_connect_ip_label, s_connect_hint_label, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 18);

    s_connect_status_label = lv_label_create(panel);
    lv_label_set_text(s_connect_status_label, "Inicializando conectividade...");
    lv_obj_set_width(s_connect_status_label, 248);
    lv_obj_set_style_text_color(s_connect_status_label, lv_color_hex(0x6E96B5), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_connect_status_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_connect_status_label, LV_ALIGN_BOTTOM_LEFT, 0, 0);
}

/**
 * @brief Faz a transição da splash screen para o dashboard principal.
 *
 * @param[in] timer Timer one-shot do LVGL.
 */
static void lvgl_show_dashboard_cb(lv_timer_t *timer)
{
    dashboard_snapshot_t snapshot = {0};

    (void)timer;

    dashboard_service_get_snapshot(&snapshot);

    if (snapshot.provisioning_mode || !snapshot.wifi_connected) {
        if (s_connect_screen != NULL) {
            lv_screen_load_anim(s_connect_screen, LV_SCR_LOAD_ANIM_FADE_IN, LVGL_SCREEN_FADE_MS, 0, true);
        }
        return;
    }

    if (s_screen == NULL) {
        return;
    }

    lv_screen_load_anim(s_screen, LV_SCR_LOAD_ANIM_FADE_IN, LVGL_SCREEN_FADE_MS, 0, true);
}

/**
 * @brief Monta a interface gráfica principal do dashboard conectado.
 */
static void lvgl_create_dashboard_ui(void)
{
    lv_obj_t *hero_card = NULL;
    lv_obj_t *weather_card = NULL;
    lv_obj_t *info_card = NULL;
    lv_obj_t *title = NULL;
    lv_obj_t *subtitle = NULL;
    lv_obj_t *info_title = NULL;

    s_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_screen);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(s_screen, lv_color_hex(0xECF7FF), LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(s_screen, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, LV_PART_MAIN);

    title = lv_label_create(s_screen);
    lv_label_set_text(title, "Live Weather Desk");
    lv_obj_set_style_text_color(title, lv_color_hex(0x163B59), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_22, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 18, 14);

    s_wifi_badge = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_wifi_badge);
    lv_obj_set_size(s_wifi_badge, 12, 12);
    lv_obj_set_style_radius(s_wifi_badge, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_wifi_badge, lv_color_hex(0xB45309), LV_PART_MAIN);
    lv_obj_align(s_wifi_badge, LV_ALIGN_TOP_RIGHT, -20, 18);

    subtitle = lv_label_create(s_screen);
    lv_label_set_text(subtitle, "ESP32-S3 + Wi-Fi + LVGL");
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x5F87A8), LV_PART_MAIN);
    lv_obj_set_style_text_font(subtitle, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(subtitle, title, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 2);

    hero_card = lvgl_create_card(s_screen, 280, 138);
    lv_obj_align(hero_card, LV_ALIGN_TOP_MID, 0, 62);

    s_location_label = lv_label_create(hero_card);
    lv_label_set_text(s_location_label, "Localizacao pendente");
    lv_obj_set_style_text_color(s_location_label, lv_color_hex(0x355D7B), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_location_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_location_label, LV_ALIGN_TOP_LEFT, 0, 0);

    s_time_label = lv_label_create(hero_card);
    lv_label_set_text(s_time_label, "--:--");
    lv_obj_set_style_text_color(s_time_label, lv_color_hex(0x173B59), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_time_label, &lv_font_montserrat_22, LV_PART_MAIN);
    lv_obj_align(s_time_label, LV_ALIGN_TOP_RIGHT, 0, 15);

    s_date_label = lv_label_create(hero_card);
    lv_label_set_text(s_date_label, "Aguardando sincronizacao");
    lv_obj_set_style_text_color(s_date_label, lv_color_hex(0x6C95B6), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_date_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(s_date_label, s_time_label, LV_ALIGN_OUT_BOTTOM_RIGHT, 0, -14);

    s_temp_label = lv_label_create(hero_card);
    lv_label_set_text(s_temp_label, "--.- C");
    lv_obj_set_style_text_color(s_temp_label, lv_color_hex(0x1F6FA8), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_temp_label, &lv_font_montserrat_22, LV_PART_MAIN);
    lv_obj_align(hero_card, LV_ALIGN_TOP_MID, 0, 58);
    lv_obj_align(s_temp_label, LV_ALIGN_LEFT_MID, 0, -2);

    s_temp_range_label = lv_label_create(hero_card);
    lv_label_set_text(s_temp_range_label, "Min --.- C  Max --.- C");
    lv_obj_set_style_text_color(s_temp_range_label, lv_color_hex(0x5C85A4), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_temp_range_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_temp_range_label, LV_ALIGN_LEFT_MID, 0, 14);

    s_weather_label = lv_label_create(hero_card);
    lv_label_set_text(s_weather_label, "Consultando clima...");
    lv_obj_set_style_text_color(s_weather_label, lv_color_hex(0x355D7B), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_weather_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_width(s_weather_label, 248);
    lv_obj_align(s_weather_label, LV_ALIGN_LEFT_MID, 0, 32);

    s_status_label = lv_label_create(hero_card);
    lv_label_set_text(s_status_label, "Inicializando conectividade...");
    lv_obj_set_width(s_status_label, 248);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(0x6E96B5), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_status_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_status_label, LV_ALIGN_BOTTOM_LEFT, 0, 4);

    weather_card = lvgl_create_card(s_screen, 280, 92);
    lv_obj_align(weather_card, LV_ALIGN_TOP_MID, 0, 214);

    s_humidity_label = lv_label_create(weather_card);
    lv_label_set_text(s_humidity_label, "Umidade --%");
    lv_obj_set_style_text_color(s_humidity_label, lv_color_hex(0x1B4E75), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_humidity_label, &lv_font_montserrat_22, LV_PART_MAIN);
    lv_obj_align(s_humidity_label, LV_ALIGN_TOP_LEFT, 0, 0);

    s_wind_label = lv_label_create(weather_card);
    lv_label_set_text(s_wind_label, "Vento --.- km/h");
    lv_obj_set_style_text_color(s_wind_label, lv_color_hex(0x386685), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_wind_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_wind_label, LV_ALIGN_LEFT_MID, 0, 6);

    s_coord_label = lv_label_create(weather_card);
    lv_label_set_text(s_coord_label, "Latitude e longitude indisponiveis");
    lv_obj_set_style_text_color(s_coord_label, lv_color_hex(0x6E96B5), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_coord_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(s_coord_label, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    info_card = lvgl_create_card(s_screen, 280, 138);
    lv_obj_align(info_card, LV_ALIGN_BOTTOM_MID, 0, -18);

    info_title = lv_label_create(info_card);
    lv_label_set_text(info_title, "Pulse da Conexao");
    lv_obj_set_style_text_color(info_title, lv_color_hex(0x163B59), LV_PART_MAIN);
    lv_obj_set_style_text_font(info_title, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(info_title, LV_ALIGN_TOP_LEFT, 0, 0);

    s_meta_caption = lvgl_create_section_pill(info_card, "LOCAL");
    lv_obj_align_to(s_meta_caption, info_title, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 10);

    s_meta_label = lv_label_create(info_card);
    lv_label_set_text(s_meta_label, "Pais pendente  |  Timezone pendente");
    lv_obj_set_width(s_meta_label, 252);
    lv_obj_set_style_text_color(s_meta_label, lv_color_hex(0x355D7B), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_meta_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(s_meta_label, s_meta_caption, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 8);

    s_sync_caption = lvgl_create_section_pill(info_card, "STATUS");
    lv_obj_align_to(s_sync_caption, s_meta_label, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 12);

    s_sync_label = lv_label_create(info_card);
    lv_label_set_text(s_sync_label, "Horario --  |  Localizacao --  |  Clima --");
    lv_obj_set_width(s_sync_label, 252);
    lv_obj_set_style_text_color(s_sync_label, lv_color_hex(0x355D7B), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_sync_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(s_sync_label, s_sync_caption, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 8);

    s_network_caption = lvgl_create_section_pill(info_card, "REDE");
    lv_obj_align_to(s_network_caption, s_sync_label, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 12);

    s_network_label = lv_label_create(info_card);
    lv_label_set_text(s_network_label, "Wi-Fi offline  |  Acesso 192.168.4.1  |  Origem rede");
    lv_obj_set_width(s_network_label, 252);
    lv_obj_set_style_text_color(s_network_label, lv_color_hex(0x6E96B5), LV_PART_MAIN);
    lv_obj_set_style_text_font(s_network_label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align_to(s_network_label, s_network_caption, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 8);

    lv_timer_create(lvgl_dashboard_refresh_cb, DASHBOARD_UI_REFRESH_MS, NULL);
    lvgl_dashboard_refresh_cb(NULL);
}

/**
 * @brief Inicializa o display e o dispositivo de entrada do LVGL.
 */
static void lvgl_init_runtime(void)
{
    const size_t draw_buffer_pixels = (size_t)ST7796_H_RES * (size_t)ST7796_DRAW_BUFFER_LINES;
    const size_t draw_buffer_size = draw_buffer_pixels * sizeof(uint16_t);
    void *buf1 = NULL;
    void *buf2 = NULL;
    lv_display_t *display = NULL;
    lv_indev_t *indev = NULL;

    lv_init();

    buf1 = st7796_alloc_dma_buffer(s_lcd, draw_buffer_size);
    buf2 = st7796_alloc_dma_buffer(s_lcd, draw_buffer_size);
    ESP_ERROR_CHECK(buf1 ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(buf2 ? ESP_OK : ESP_ERR_NO_MEM);

    display = lv_display_create(ST7796_H_RES, ST7796_V_RES);
    ESP_ERROR_CHECK(display ? ESP_OK : ESP_FAIL);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(display, lvgl_flush_cb);
    lv_display_set_buffers(display, buf1, buf2, draw_buffer_size, LV_DISPLAY_RENDER_MODE_PARTIAL);

    indev = lv_indev_create();
    ESP_ERROR_CHECK(indev ? ESP_OK : ESP_FAIL);
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, lvgl_touch_read_cb);

    {
        const esp_timer_create_args_t timer_args = {
            .callback = lvgl_tick_cb,
            .name = "lvgl_tick",
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_lvgl_tick_timer));
        ESP_ERROR_CHECK(esp_timer_start_periodic(s_lvgl_tick_timer, LVGL_TICK_PERIOD_MS * 1000ULL));
    }
}

/**
 * @brief Task dedicada ao processamento do LVGL.
 *
 * @param[in] arg Contexto não utilizado.
 */
static void lvgl_task(void *arg)
{
    lv_timer_t *splash_timer = NULL;

    (void)arg;

    lvgl_create_splash_ui();
    lvgl_create_connect_ui();
    lvgl_create_dashboard_ui();
    splash_timer = lv_timer_create(lvgl_show_dashboard_cb, LVGL_SPLASH_DURATION_MS, NULL);
    if (splash_timer != NULL) {
        lv_timer_set_repeat_count(splash_timer, 1);
    }
    ESP_LOGI(TAG, "Dashboard LVGL iniciado.");

    while (true) {
        uint32_t delay_ms = lv_timer_handler();
        if (delay_ms > LVGL_TASK_PERIOD_MS) {
            delay_ms = LVGL_TASK_PERIOD_MS;
        }
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

/**
 * @brief Inicializa o LVGL, a tela principal e a task dedicada da interface.
 */
void lvgl_app_start(st7796_handle_t lcd, ft6336u_handle_t touch)
{
    s_lcd = lcd;
    s_touch = touch;

    ESP_ERROR_CHECK(s_lcd ? ESP_OK : ESP_ERR_INVALID_ARG);
    lvgl_init_runtime();
    xTaskCreate(lvgl_task, "lvgl", ST7796_LVGL_TASK_STACK_SIZE, NULL, ST7796_LVGL_TASK_PRIORITY, NULL);
}
