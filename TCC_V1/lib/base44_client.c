/**
 * base44_client.c — envio HTTPS (TLS) para a API de entidades do Base44.
 *
 * Mudanças em relação à versão anterior:
 *  - tensão das fases sem sensor vai como null (ou replicada, ver config.h);
 *  - timestamp em ISO 8601 com fuso (-03:00) — antes ia sem fuso e o
 *    Base44 tratava como UTC, deslocando o gráfico em 3 h;
 *  - reconexão automática do WiFi se a rede cair;
 *  - todas as chamadas ao lwIP dentro de cyw43_arch_lwip_begin/end
 *    (exigência do modo threadsafe_background);
 *  - watchdog alimentado durante a espera do TLS;
 *  - mesma rotina de POST reaproveitada para PhaseReading e LoadForecast.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/pbuf.h"
#include "lwip/altcp_tcp.h"
#include "lwip/altcp_tls.h"
#include "lwip/dns.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/ssl.h"
#include "pico/aon_timer.h"

#include "config.h"
#include "base44_client.h"
#include "wdt_mgr.h"

/* Exigido por MBEDTLS_PLATFORM_MS_TIME_ALT (só para timeouts internos do TLS). */
mbedtls_ms_time_t mbedtls_ms_time(void) {
    return (mbedtls_ms_time_t)to_ms_since_boot(get_absolute_time());
}

#define BASE44_PORT           443
#define BASE44_RESP_BUF_LEN   1536
#define BASE44_BODY_BUF_LEN   1536
#define BASE44_REQ_BUF_LEN    (BASE44_BODY_BUF_LEN + 512)

typedef struct {
    struct altcp_pcb *pcb;
    volatile bool complete;
    volatile bool ok;
    char resp[BASE44_RESP_BUF_LEN];
    size_t resp_len;
} base44_ctx_t;

static struct altcp_tls_config *s_tls_config = NULL;
static bool        s_wifi_inicializado = false;
static const char *s_ssid = NULL;
static const char *s_senha = NULL;
static uint32_t    s_ultima_tentativa_wifi_ms = 0;
static char        s_req_buf[BASE44_REQ_BUF_LEN];
static char        s_body[BASE44_BODY_BUF_LEN];

static inline uint32_t agora_ms(void) { return to_ms_since_boot(get_absolute_time()); }

/* ======================== callbacks lwIP ======================== */

static err_t base44_close(base44_ctx_t *ctx) {
    err_t err = ERR_OK;
    ctx->complete = true;
    if (ctx->pcb) {
        altcp_arg(ctx->pcb, NULL);
        altcp_poll(ctx->pcb, NULL, 0);
        altcp_recv(ctx->pcb, NULL);
        altcp_err(ctx->pcb, NULL);
        err = altcp_close(ctx->pcb);
        if (err != ERR_OK) {
            altcp_abort(ctx->pcb);
            err = ERR_ABRT;
        }
        ctx->pcb = NULL;
    }
    return err;
}

static err_t base44_recv_cb(void *arg, struct altcp_pcb *pcb, struct pbuf *p, err_t err) {
    base44_ctx_t *ctx = (base44_ctx_t *)arg;
    if (!ctx) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p) return base44_close(ctx);   /* servidor fechou: resposta completa */

    if (err == ERR_OK && p->tot_len > 0) {
        size_t space = (BASE44_RESP_BUF_LEN - 1) - ctx->resp_len;
        size_t copy_len = p->tot_len < space ? p->tot_len : space;
        if (copy_len > 0) {
            pbuf_copy_partial(p, ctx->resp + ctx->resp_len, copy_len, 0);
            ctx->resp_len += copy_len;
            ctx->resp[ctx->resp_len] = '\0';
        }
        altcp_recved(pcb, p->tot_len);
    }
    pbuf_free(p);
    return ERR_OK;
}

static void base44_err_cb(void *arg, err_t err) {
    base44_ctx_t *ctx = (base44_ctx_t *)arg;
    if (!ctx) return;
    printf("[BASE44] erro de conexao, err=%d\n", err);
    ctx->pcb = NULL;   /* o lwIP já liberou o pcb — não pode mais ser usado */
    ctx->ok = false;
    ctx->complete = true;
}

static err_t base44_poll_cb(void *arg, struct altcp_pcb *pcb) {
    (void)pcb;
    base44_ctx_t *ctx = (base44_ctx_t *)arg;
    if (!ctx) return ERR_OK;
    return base44_close(ctx);
}

static err_t base44_connected_cb(void *arg, struct altcp_pcb *pcb, err_t err) {
    base44_ctx_t *ctx = (base44_ctx_t *)arg;
    if (err != ERR_OK) { ctx->ok = false; return base44_close(ctx); }

    if (altcp_write(pcb, s_req_buf, strlen(s_req_buf), TCP_WRITE_FLAG_COPY) != ERR_OK) {
        printf("[BASE44] altcp_write() falhou (pouca memoria?)\n");
        ctx->ok = false;
        return base44_close(ctx);
    }
    altcp_output(pcb);
    return ERR_OK;
}

/* chamada com o lock do lwIP já pego */
static void base44_connect_ip(const ip_addr_t *ip, base44_ctx_t *ctx) {
    err_t err = altcp_connect(ctx->pcb, ip, BASE44_PORT, base44_connected_cb);
    if (err != ERR_OK) {
        printf("[BASE44] altcp_connect() falhou, err=%d\n", err);
        ctx->ok = false;
        base44_close(ctx);
    }
}

static void base44_dns_cb(const char *name, const ip_addr_t *ip, void *arg) {
    base44_ctx_t *ctx = (base44_ctx_t *)arg;
    if (ip) {
        base44_connect_ip(ip, ctx);
    } else {
        printf("[BASE44] DNS falhou para %s\n", name);
        ctx->ok = false;
        base44_close(ctx);
    }
}

/* ======================== WiFi ======================== */

bool base44_client_wifi_inicializado(void) { return s_wifi_inicializado; }

bool base44_client_wifi_conectado(void) {
    if (!s_wifi_inicializado) return false;
    return cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP;
}

static bool conectar_uma_vez(uint32_t timeout_ms) {
    wdt_mgr_service();
    int r = cyw43_arch_wifi_connect_timeout_ms(s_ssid, s_senha, CYW43_AUTH_WPA2_AES_PSK, timeout_ms);
    wdt_mgr_service();
    if (r != 0) {
        printf("[WIFI] Falha ao conectar em '%s' (codigo %d)\n", s_ssid, r);
        return false;
    }
    /* Power-save desligado: evita picos de corrente que atrapalham o SD. */
    cyw43_wifi_pm(&cyw43_state, CYW43_NO_POWERSAVE_MODE);
    printf("[WIFI] Conectado. IP: %s\n", ip4addr_ntoa(netif_ip4_addr(netif_list)));
    return true;
}

bool base44_client_connect_wifi(const char *ssid, const char *password) {
    s_ssid = ssid;
    s_senha = password;

    if (!s_wifi_inicializado) {
        if (cyw43_arch_init()) {
            printf("[WIFI] ERRO ao inicializar o chip CYW43\n");
            return false;
        }
        cyw43_arch_enable_sta_mode();
        s_wifi_inicializado = true;
    }

    printf("[WIFI] Conectando a '%s'...\n", ssid);
    for (int tentativa = 1; tentativa <= 3; tentativa++) {
        if (conectar_uma_vez(7000)) return true;   /* 7 s < WDT_TIMEOUT_MS */
        if (tentativa < 3) { wdt_mgr_service(); sleep_ms(1000); }
    }
    printf("[WIFI] Sem rede por enquanto — vou tentar de novo a cada %d s\n",
           BASE44_WIFI_RETRY_MS / 1000);
    s_ultima_tentativa_wifi_ms = agora_ms();
    return false;
}

bool base44_client_garantir_wifi(void) {
    if (!s_wifi_inicializado) return false;
    if (base44_client_wifi_conectado()) return true;
    if (agora_ms() - s_ultima_tentativa_wifi_ms < BASE44_WIFI_RETRY_MS) return false;

    s_ultima_tentativa_wifi_ms = agora_ms();
    printf("[WIFI] Link caiu, tentando reconectar...\n");
    return conectar_uma_vez(7000);
}

/* ======================== Timestamps ======================== */

void base44_format_epoch(uint32_t epoch_local_s, char *buf, size_t len) {
    time_t t = (time_t)epoch_local_s;
    struct tm tm_info;
    gmtime_r(&t, &tm_info);   /* o epoch JÁ está em hora local; gmtime só "quebra" os campos */
    snprintf(buf, len, "%04d-%02d-%02dT%02d:%02d:%02d%s",
             tm_info.tm_year + 1900, tm_info.tm_mon + 1, tm_info.tm_mday,
             tm_info.tm_hour, tm_info.tm_min, tm_info.tm_sec, BASE44_FUSO);
}

void base44_format_timestamp(char *buf, size_t len) {
    struct timespec ts;
    if (aon_timer_get_time(&ts)) {
        base44_format_epoch((uint32_t)ts.tv_sec, buf, len);
    } else {
        snprintf(buf, len, "2026-01-01T00:00:00%s", BASE44_FUSO);
    }
}

/* ======================== POST genérico ======================== */

static int http_status(const char *resp) {
    /* "HTTP/1.1 201 Created" -> 201 */
    if (strncmp(resp, "HTTP/1.", 7) != 0) return -1;
    const char *sp = strchr(resp, ' ');
    return sp ? atoi(sp + 1) : -1;
}

static bool base44_post(const char *path, const char *body, int body_len) {
    if (!base44_client_garantir_wifi()) {
        printf("[BASE44] Sem WiFi, envio ignorado (dados continuam no SD)\n");
        return false;
    }

    int req_len = snprintf(s_req_buf, sizeof(s_req_buf),
        "POST %s HTTP/1.1\r\n"
        "Host: %s\r\n"
        "api_key: %s\r\n"
        "appId: %s\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%s",
        path, BASE44_HOST, BASE44_API_KEY, BASE44_APP_ID, body_len, body);
    if (req_len >= (int)sizeof(s_req_buf)) {
        printf("[BASE44] Requisicao maior que o buffer (%d bytes)\n", req_len);
        return false;
    }

    static base44_ctx_t ctx;   /* static: não fica na pilha se um callback chegar atrasado */
    memset(&ctx, 0, sizeof(ctx));
    ctx.ok = true;

    cyw43_arch_lwip_begin();
    if (!s_tls_config) {
        /* Sem verificação de certificado CA (aceitável em bancada/TCC). */
        s_tls_config = altcp_tls_create_config_client(NULL, 0);
    }
    if (s_tls_config) ctx.pcb = altcp_tls_new(s_tls_config, IPADDR_TYPE_ANY);
    if (!ctx.pcb) {
        cyw43_arch_lwip_end();
        printf("[BASE44] Falha ao criar conexao TLS (memoria?)\n");
        return false;
    }

    altcp_arg(ctx.pcb, &ctx);
    altcp_poll(ctx.pcb, base44_poll_cb, (BASE44_TIMEOUT_MS / 500) + 2); /* unidade = 0,5 s */
    altcp_recv(ctx.pcb, base44_recv_cb);
    altcp_err(ctx.pcb, base44_err_cb);
    mbedtls_ssl_set_hostname(altcp_tls_context(ctx.pcb), BASE44_HOST);

    ip_addr_t resolved;
    err_t derr = dns_gethostbyname(BASE44_HOST, &resolved, base44_dns_cb, &ctx);
    if (derr == ERR_OK) {
        base44_connect_ip(&resolved, &ctx);
    } else if (derr != ERR_INPROGRESS) {
        printf("[BASE44] Erro de DNS (%d)\n", derr);
        ctx.ok = false;
        base44_close(&ctx);
    }
    cyw43_arch_lwip_end();

    uint32_t inicio = agora_ms();
    while (!ctx.complete) {
        wdt_mgr_service();
        if (agora_ms() - inicio > BASE44_TIMEOUT_MS) {
            printf("[BASE44] Timeout (%d ms)\n", BASE44_TIMEOUT_MS);
            cyw43_arch_lwip_begin();
            ctx.ok = false;
            base44_close(&ctx);
            cyw43_arch_lwip_end();
            break;
        }
        sleep_ms(20);
    }

    int status = http_status(ctx.resp);
    bool ok = ctx.ok && status >= 200 && status < 300;
    if (ok) {
        printf("[BASE44] %s -> HTTP %d (%lu ms)\n", path, status,
               (unsigned long)(agora_ms() - inicio));
    } else {
        /* imprime só o começo da resposta: status + mensagem de erro do Base44 */
        printf("[BASE44] %s FALHOU (HTTP %d). Resposta:\n%.400s\n", path, status, ctx.resp);
    }
    return ok;
}

/* ======================== JSON helpers ======================== */

/* Escreve um float ou null (JSON não tem NaN). */
static int json_float(char *dst, size_t len, float v, int casas) {
    if (!isfinite(v)) return snprintf(dst, len, "null");
    return snprintf(dst, len, "%.*f", casas, (double)v);
}

#define APPEND(...) do { \
        int _n = snprintf(s_body + pos, sizeof(s_body) - pos, __VA_ARGS__); \
        if (_n < 0 || pos + _n >= (int)sizeof(s_body)) { goto estouro; } \
        pos += _n; \
    } while (0)
#define APPEND_F(v, c) do { \
        int _n = json_float(s_body + pos, sizeof(s_body) - pos, (v), (c)); \
        if (_n < 0 || pos + _n >= (int)sizeof(s_body)) { goto estouro; } \
        pos += _n; \
    } while (0)

bool base44_client_send_bulk(const char *timestamp_iso, const base44_reading_t *readings, int count) {
    if (count <= 0) return false;
    int pos = 0;
    APPEND("[");
    for (int i = 0; i < count; i++) {
        APPEND("%s{\"timestamp\":\"%s\",\"phase\":\"%s\",\"voltage_v\":",
               i ? "," : "", timestamp_iso, readings[i].phase);
        APPEND_F(readings[i].voltage_v, 2);
        APPEND(",\"current_a\":");
        APPEND_F(readings[i].current_a, 3);
        APPEND("}");
    }
    APPEND("]");
    return base44_post("/api/entities/PhaseReading/bulk", s_body, pos);

estouro:
    printf("[BASE44] JSON maior que o buffer\n");
    return false;
}

bool base44_client_send_forecast(const previsao_resultado_t *r) {
    char emitido[32], alvo[32];
    base44_format_epoch(r->epoch_fim_s, emitido, sizeof(emitido));
    int pos = 0;
    APPEND("[");
    for (int h = 0; h < PREV_HORIZONTE; h++) {
        base44_format_epoch(r->epoch_fim_s + (uint32_t)h * r->intervalo_s, alvo, sizeof(alvo));
        APPEND("%s{\"issued_at\":\"%s\",\"target_time\":\"%s\",\"horizon_step\":%d,"
               "\"interval_min\":%lu,\"predicted_kva\":",
               h ? "," : "", emitido, alvo, h + 1, (unsigned long)(r->intervalo_s / 60));
        APPEND_F(r->prev_kva[h], 4);
        APPEND(",\"last_actual_kva\":");
        APPEND_F(r->real_kva, 4);
        APPEND(",\"mae_model_kva\":");
        APPEND_F(r->mae_modelo_kva, 4);
        APPEND(",\"mae_naive_kva\":");
        APPEND_F(r->mae_ingenuo_kva, 4);
        APPEND(",\"warmed_up\":%s}", r->aquecido ? "true" : "false");
    }
    APPEND("]");
    return base44_post("/api/entities/LoadForecast/bulk", s_body, pos);

estouro:
    printf("[BASE44] JSON maior que o buffer\n");
    return false;
}
