#ifndef BASE44_CLIENT_H
#define BASE44_CLIENT_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "previsao.h"

typedef struct {
    const char *phase;     /* "F1", "F2", "F3" ou "N" */
    float voltage_v;       /* NAN = fase sem sensor -> vai como null no JSON */
    float current_a;
} base44_reading_t;

/* Inicializa o chip WiFi e tenta conectar. Retorna true se conectou.
 * Mesmo se falhar, o driver fica inicializado e o cliente tenta
 * reconectar sozinho depois (ver base44_client_garantir_wifi). */
bool base44_client_connect_wifi(const char *ssid, const char *password);

/* true se o chip WiFi foi inicializado (mesmo que a rede tenha caído). */
bool base44_client_wifi_inicializado(void);

/* true se o link está de pé AGORA. */
bool base44_client_wifi_conectado(void);

/* Se o link caiu, tenta reconectar (no máximo a cada
 * BASE44_WIFI_RETRY_MS). Retorna true se estiver conectado ao final. */
bool base44_client_garantir_wifi(void);

/* Envia um lote de leituras para PhaseReading/bulk. Bloqueia até
 * terminar (handshake TLS: 1-3 s), mas alimenta o watchdog enquanto
 * espera. Retorna true em HTTP 2xx. */
bool base44_client_send_bulk(const char *timestamp_iso, const base44_reading_t *readings, int count);

/* Envia a previsão para LoadForecast/bulk (um registro por passo do horizonte). */
bool base44_client_send_forecast(const previsao_resultado_t *r);

/* "YYYY-MM-DDTHH:MM:SS-03:00" com a hora atual / com um epoch local. */
void base44_format_timestamp(char *buf, size_t len);
void base44_format_epoch(uint32_t epoch_local_s, char *buf, size_t len);

#endif
