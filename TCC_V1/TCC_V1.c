/**
 * TCC_V1.c — Analisador de Qualidade de Energia (3 fases + neutro)
 * Raspberry Pi Pico 2 W (RP2350) — Pico SDK 2.x
 *
 * Divisão de tarefas entre os núcleos:
 *
 *   NÚCLEO 0 (este arquivo)              NÚCLEO 1 (nucleo1.c)
 *   ───────────────────────              ────────────────────
 *   WiFi / TLS / Base44                  calibração dos canais
 *   NTP                                  leitura MUX + ADC (medicao.c)
 *   cartão SD                            potência aparente
 *   OLED + botões                        previsão de demanda (previsao.c)
 *   watchdog (único que alimenta)        batimento p/ o watchdog
 *
 *          ┌──── g_fila_medicoes ─────┐
 *   C1 ───►│                          ├───► C0
 *          └──── g_fila_previsoes ────┘
 *
 * O driver WiFi (cyw43, modo threadsafe_background) roda por interrupção
 * no núcleo onde foi inicializado — o núcleo 0. O núcleo 1 nunca toca
 * em WiFi/lwIP, SD ou I2C, então não há disputa de periféricos.
 */

#include <math.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/time.h"
#include "hardware/gpio.h"

#include "config.h"
#include "medicao.h"
#include "sd_logger.h"
#include "oled_display.h"
#include "ntp_sync.h"
#include "base44_client.h"
#include "nucleo1.h"
#include "previsao.h"
#include "wdt_mgr.h"

#define NTP_RETRY_MS  (5u * 60u * 1000u)   /* re-tenta o NTP a cada 5 min se falhou */

/* ===== Botões via POLLING em timer de hardware =====
 * (ver histórico: IRQ de GPIO conflita com o cyw43, por isso timer) */
static volatile bool button_next_flag  = false;
static volatile bool button_mount_flag = false;
static bool prev_next_state  = false;
static bool prev_mount_state = false;
static repeating_timer_t button_poll_timer;

static sd_status_t current_sd_status = SD_STATUS_NOT_INIT;

static bool button_poll_callback(repeating_timer_t *rt) {
    (void)rt;
    bool next_state  = gpio_get(BUTTON_NEXT_PIN);
    bool mount_state = gpio_get(BUTTON_MOUNT_PIN);

    if (next_state && !prev_next_state) {
        button_next_flag = true;
        oled_display_next_page();
    }
    if (mount_state && !prev_mount_state) {
        button_mount_flag = true;
    }
    prev_next_state  = next_state;
    prev_mount_state = mount_state;
    return true;
}

static void handle_buttons(void) {
    if (button_next_flag) {
        button_next_flag = false;
        printf("[BOTAO_NEXT] Proxima pagina\n");
    }

    if (button_mount_flag) {
        button_mount_flag = false;
        printf("[BOTAO_MOUNT] Montar/Desmontar SD\n");
        wdt_mgr_etapa_core0(ETAPA_SD);

        if (current_sd_status == SD_STATUS_MOUNTED || current_sd_status == SD_STATUS_LOGGING) {
            current_sd_status = SD_STATUS_UNMOUNTING;
            current_sd_status = sd_logger_unmount() ? SD_STATUS_NOT_INIT : SD_STATUS_FAILED;
        } else {
            current_sd_status = SD_STATUS_MOUNTING;
            current_sd_status = sd_logger_mount() ? SD_STATUS_MOUNTED : SD_STATUS_FAILED;
        }
        wdt_mgr_etapa_core0(ETAPA_LOOP);
    }
}

static void configurar_botoes(void) {
    const uint pinos[] = { BUTTON_NEXT_PIN, BUTTON_MOUNT_PIN };
    for (int i = 0; i < 2; i++) {
        gpio_init(pinos[i]);
        gpio_set_function(pinos[i], GPIO_FUNC_SIO);
        gpio_set_dir(pinos[i], GPIO_IN);
        gpio_pull_down(pinos[i]);
    }
    sleep_ms(100);
    add_repeating_timer_ms(-20, button_poll_callback, NULL, &button_poll_timer);
    printf("[CHECK] Botoes prontos (polling via timer de 20 ms)\n");
}

static const char *status_corrente(float a) {
    if (a == 0.0f)  return "SEM CARGA";
    if (a < 1.0f)   return "LEVE";
    if (a < 10.0f)  return "NORMAL";
    if (a < 50.0f)  return "ALTO";
    return "CRITICO";
}

static const char *status_tensao(float v) {
    if (v < 10.0f)  return "SEM REDE";
    if (v > 250.0f) return "ALERTA";
    return "OK";
}

static void imprimir_medicao(const medicao_msg_t *m) {
    int n_canais;
    const canal_t *canais = nucleo1_canais(&n_canais);
    for (int i = 0; i < n_canais && i < m->n_canais; i++) {
        const leitura_t *l = &m->bruto[i];
        bool corrente = canais[i].tipo == CANAL_CORRENTE;
        printf("%-8s %-6.3f     %-7.4f    %-7.4f    %-10s %s\n",
               canais[i].nome, l->valor, l->vrms_ac, l->dc_v,
               corrente ? "A" : "V",
               corrente ? status_corrente(l->valor) : status_tensao(l->valor));
    }
    printf("S total = %.1f VA%s\n\n", m->s_total_va,
           (isnan(m->v_v[1]) || isnan(m->v_v[2])) ? "  (F2/F3 com tensao estimada = V1)" : "");
}

static void imprimir_previsao(const previsao_resultado_t *r) {
    printf("[PREV] Intervalo fechado (%lu amostras): real = %.3f kVA | prox:",
           (unsigned long)r->n_amostras, r->real_kva);
    for (int h = 0; h < PREV_HORIZONTE; h++) printf(" %.3f", r->prev_kva[h]);
    if (r->aquecido) {
        printf(" | MAE modelo %.3f x persistencia %.3f kVA%s\n",
               r->mae_modelo_kva, r->mae_ingenuo_kva,
               r->mae_modelo_kva < r->mae_ingenuo_kva ? "  (modelo melhor)" : "");
    } else {
        printf(" | aquecendo (%lu/%d intervalos)\n",
               (unsigned long)r->n_intervalos, PREV_ORDEM_AR);
    }

    float th[PREV_N_FEAT];
    previsao_coeficientes(th);
    printf("[PREV] theta:");
    for (int i = 0; i < PREV_N_FEAT; i++) printf(" %.3f", th[i]);
    printf("\n");
}

int main(void) {
    stdio_usb_init();
    for (int i = 0; i < 50 && !stdio_usb_connected(); i++) sleep_ms(100);

    printf("\n================================================\n");
    printf("  Analisador de Qualidade de Energia            \n");
    printf("  Raspberry Pi Pico 2 W (RP2350, 2 nucleos)     \n");
    printf("================================================\n\n");

    /* Watchdog o mais cedo possível. Daqui em diante todo laço de
     * espera do núcleo 0 chama wdt_mgr_service(). */
    wdt_mgr_init(WDT_TIMEOUT_MS);
    wdt_mgr_etapa_core0(ETAPA_BOOT);

    medicao_init();
    oled_display_init();

    /* 1) SD primeiro — reivindica os canais de DMA antes do WiFi.
     * Se o último reset por watchdog aconteceu DENTRO do SD (cartão com
     * defeito/mal encaixado travando o SPI), pula o SD neste boot para
     * não entrar num ciclo infinito de resets. Dá para montar depois
     * pelo botão 2. */
    wdt_mgr_etapa_core0(ETAPA_SD);
    if (wdt_mgr_etapa_travada_core0() == ETAPA_SD) {
        current_sd_status = SD_STATUS_FAILED;
        printf("[SD] Ultimo travamento foi no SD — iniciando SEM cartao.\n\n");
    } else if (sd_logger_init()) {
        current_sd_status = SD_STATUS_MOUNTED;
        printf("[SD] Cartao montado e pronto para gravar.\n\n");
    } else {
        current_sd_status = SD_STATUS_FAILED;
        printf("[AVISO] Sistema vai continuar SEM backup em SD.\n\n");
    }
    wdt_mgr_service();

    /* 2) WiFi + NTP */
    wdt_mgr_etapa_core0(ETAPA_WIFI);
    bool wifi_ok = base44_client_connect_wifi(WIFI_SSID, WIFI_PASSWORD);
    bool ntp_ok = false;
    wdt_mgr_etapa_core0(ETAPA_NTP);
    if (wifi_ok) {
        ntp_ok = ntp_sync_time_wifi_connected();
    } else {
        printf("[MAIN] Sem WiFi agora — vou insistir em segundo plano.\n");
    }
    wdt_mgr_service();

    /* 3) Botões */
    configurar_botoes();

    /* 4) Lança o núcleo 1 (calibração + medição + previsão) */
    printf("[MAIN] Iniciando nucleo 1...\n");
    nucleo1_iniciar();
    wdt_mgr_monitorar_core1(true);
    while (!nucleo1_calibrado()) {
        wdt_mgr_service();   /* só alimenta se o núcleo 1 estiver vivo */
        sleep_ms(50);
    }
    printf("[MAIN] Nucleo 1 calibrado. Operacao normal.\n\n");
    printf("%-8s %-10s %-10s %-10s %-10s %-10s\n",
           "Canal", "Valor", "Vrms AC", "DC (V)", "Unidade", "Status");

    uint32_t proximo_log_ms    = 0;
    uint32_t proximo_envio_ms  = 0;
    uint32_t proximo_ntp_ms    = to_ms_since_boot(get_absolute_time()) + NTP_RETRY_MS;
    bool     tem_medicao       = false;
    medicao_msg_t ultima;

    while (true) {
        wdt_mgr_etapa_core0(ETAPA_LOOP);
        wdt_mgr_service();
        handle_buttons();
        uint32_t agora_ms = to_ms_since_boot(get_absolute_time());

        /* ---- novas medições do núcleo 1 ---- */
        medicao_msg_t m;
        bool nova = false;
        while (queue_try_remove(&g_fila_medicoes, &m)) { ultima = m; nova = true; }

        if (nova) {
            tem_medicao = true;
            imprimir_medicao(&ultima);

            if (sd_logger_is_logging() && (int32_t)(agora_ms - proximo_log_ms) >= 0) {
                wdt_mgr_etapa_core0(ETAPA_SD);
                sd_logger_write(ultima.t_ms, ultima.i_a, ultima.i_n_a,
                                ultima.v_v, ultima.s_va, ultima.s_total_va);
                proximo_log_ms = agora_ms + SD_LOG_INTERVAL_MS;
            }
            if (current_sd_status == SD_STATUS_MOUNTED && sd_logger_is_logging()) {
                current_sd_status = SD_STATUS_LOGGING;
            }

            wdt_mgr_etapa_core0(ETAPA_OLED);
            oled_display_show(ultima.i_a[0], ultima.i_a[1], ultima.i_a[2],
                              ultima.i_n_a, ultima.v_ref_v, current_sd_status);
            wdt_mgr_etapa_core0(ETAPA_LOOP);
        }

        /* ---- novas previsões do núcleo 1 ---- */
        previsao_resultado_t r;
        while (queue_try_remove(&g_fila_previsoes, &r)) {
            imprimir_previsao(&r);
            oled_display_set_previsao(r.real_kva, r.prev_kva[0], r.mae_modelo_kva,
                                      r.mae_ingenuo_kva, r.aquecido, true);
            if (sd_logger_is_mounted()) {
                wdt_mgr_etapa_core0(ETAPA_SD);
                sd_logger_write_previsao(&r);
            }
#if BASE44_ENVIAR_PREVISAO
            if (base44_client_wifi_inicializado()) {
                wdt_mgr_etapa_core0(ETAPA_BASE44);
                base44_client_send_forecast(&r);
            }
#endif
            wdt_mgr_etapa_core0(ETAPA_LOOP);
        }

        /* ---- envio ao Base44 ---- */
        if (tem_medicao && base44_client_wifi_inicializado() &&
            (int32_t)(agora_ms - proximo_envio_ms) >= 0) {
            wdt_mgr_etapa_core0(ETAPA_BASE44);
            char ts[32];
            base44_format_timestamp(ts, sizeof(ts));

            float v_envio[NUM_FASES];
            for (int f = 0; f < NUM_FASES; f++) {
                v_envio[f] = ultima.v_v[f];
#if BASE44_REPLICAR_TENSAO_F1
                if (isnan(v_envio[f])) v_envio[f] = ultima.v_ref_v;
#endif
            }
            base44_reading_t leituras[] = {
                { "F1", v_envio[0], ultima.i_a[0] },
                { "F2", v_envio[1], ultima.i_a[1] },
                { "F3", v_envio[2], ultima.i_a[2] },
            };
            base44_client_send_bulk(ts, leituras, 3);
            proximo_envio_ms = to_ms_since_boot(get_absolute_time()) + BASE44_SEND_INTERVAL_MS;
            wdt_mgr_etapa_core0(ETAPA_LOOP);
        }

        /* ---- NTP atrasado: se o boot ficou sem hora, tenta de novo ---- */
        if (!ntp_ok && (int32_t)(agora_ms - proximo_ntp_ms) >= 0) {
            proximo_ntp_ms = agora_ms + NTP_RETRY_MS;
            if (base44_client_garantir_wifi()) {
                wdt_mgr_etapa_core0(ETAPA_NTP);
                ntp_ok = ntp_sync_tentar_rede();
                wdt_mgr_etapa_core0(ETAPA_LOOP);
            }
        }

        sleep_ms(20);
    }
}
