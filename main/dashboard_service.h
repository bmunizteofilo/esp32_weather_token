#pragma once

/**
 * @file dashboard_service.h
 * @brief Serviço de conectividade e dados remotos para a tela de dashboard.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Snapshot thread-safe consumido pela camada de interface. */
typedef struct {
    bool wifi_connected;          /*!< Indica se a interface Wi-Fi está associada e com IP. */
    bool provisioning_mode;       /*!< Indica se o firmware está em modo de provisionamento via página web local. */
    bool time_synced;             /*!< Indica se o relógio do sistema já foi sincronizado por NTP. */
    bool location_valid;          /*!< Indica se a localização por IP foi obtida com sucesso. */
    bool weather_valid;           /*!< Indica se os dados de clima foram obtidos com sucesso. */
    bool custom_location_used;    /*!< Indica se cidade e estado configurados foram usados como origem do clima. */
    bool map_valid;               /*!< Indica se o mapa estático foi baixado com sucesso. */
    double latitude;              /*!< Latitude aproximada da localização atual. */
    double longitude;             /*!< Longitude aproximada da localização atual. */
    int temperature_c_x10;        /*!< Temperatura atual em décimos de grau Celsius. */
    int temperature_min_c_x10;    /*!< Temperatura mínima do dia em décimos de grau Celsius. */
    int temperature_max_c_x10;    /*!< Temperatura máxima do dia em décimos de grau Celsius. */
    int humidity_percent;         /*!< Umidade relativa em porcentagem. */
    int wind_speed_kmh_x10;       /*!< Velocidade do vento em décimos de km/h. */
    char city[32];                /*!< Cidade retornada pelo serviço de geolocalização. */
    char region[32];              /*!< Estado, região ou província retornada pelo serviço. */
    char country[32];             /*!< País retornado pelo serviço. */
    char timezone[48];            /*!< Timezone retornado pelo serviço de geolocalização. */
    char ip_address[16];          /*!< Endereço IPv4 atual da interface acessível pela aplicação. */
    char configured_city[32];     /*!< Cidade configurada pelo usuário na página local. */
    char configured_state[32];    /*!< Estado configurado pelo usuário na página local. */
    int utc_offset_seconds;       /*!< Deslocamento UTC em segundos associado à localização atual. */
    char weather_desc[48];        /*!< Descrição textual do clima atual. */
    char status[96];              /*!< Mensagem curta de status para a UI. */
    const uint8_t *map_data;      /*!< Ponteiro estável para o PNG do mapa estático em memória. */
    size_t map_size;              /*!< Tamanho do PNG do mapa estático em bytes. */
    uint32_t revision;            /*!< Contador monotônico incrementado a cada atualização relevante. */
} dashboard_snapshot_t;

/** @brief Inicializa Wi-Fi, NTP e a task de atualização remota do dashboard. */
esp_err_t dashboard_service_start(void);

/** @brief Copia o snapshot atual do serviço para uso pela camada de interface. */
void dashboard_service_get_snapshot(dashboard_snapshot_t *out_snapshot);

#ifdef __cplusplus
}
#endif
