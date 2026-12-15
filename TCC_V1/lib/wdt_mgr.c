/**
 * wdt_mgr.c — ver wdt_mgr.h
 *
 * Registradores scratch usados (sobrevivem a reset por watchdog, zeram
 * só ao desligar a alimentação):
 *   scratch[0] = (MAGIC << 16) | contador_de_resets
 *   scratch[1] = etapa_core0 | (etapa_core1 << 8)
 * scratch[2..7] ficam livres: o SDK usa 4-7 e o bootrom do RP2350 pode
 * usar 2-3 para parâmetros de reboot.
 */
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/watchdog.h"
#include "hardware/structs/watchdog.h"

#include "config.h"
#include "wdt_mgr.h"

#define WDT_MAGIC  0x7CC1u

static volatile uint32_t s_core1_heartbeat_ms = 0;
static volatile bool     s_monitorar_core1    = false;
static bool              s_reiniciou_wdt      = false;
static bool              s_aviso_core1_dado   = false;
static wdt_etapa_t       s_etapa_travada_c0   = (wdt_etapa_t)0;

static inline uint32_t agora_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

const char *wdt_mgr_nome_etapa(uint32_t etapa) {
    switch (etapa) {
        case ETAPA_BOOT:          return "BOOT";
        case ETAPA_SD:            return "SD";
        case ETAPA_WIFI:          return "WIFI";
        case ETAPA_NTP:           return "NTP";
        case ETAPA_LOOP:          return "LOOP";
        case ETAPA_BASE44:        return "BASE44";
        case ETAPA_OLED:          return "OLED";
        case ETAPA_C1_CALIBRACAO: return "C1_CALIBRACAO";
        case ETAPA_C1_MEDICAO:    return "C1_MEDICAO";
        case ETAPA_C1_PREVISAO:   return "C1_PREVISAO";
        default:                  return "?";
    }
}

void wdt_mgr_init(uint32_t timeout_ms) {
    uint32_t s0 = watchdog_hw->scratch[0];
    uint32_t s1 = watchdog_hw->scratch[1];
    uint32_t contador = ((s0 >> 16) == WDT_MAGIC) ? (s0 & 0xFFFFu) : 0;

    /* watchdog_enable_caused_reboot() só é verdadeiro para estouro real
     * do watchdog — não conta watchdog_reboot() feito de propósito. */
    s_reiniciou_wdt = watchdog_enable_caused_reboot();

    if (s_reiniciou_wdt) {
        contador++;
        s_etapa_travada_c0 = (wdt_etapa_t)(s1 & 0xFF);
        printf("\n!!! [WDT] Reinicio causado pelo WATCHDOG (#%lu desde energizacao)\n",
               (unsigned long)contador);
        printf("!!! [WDT] Etapa do nucleo 0 no travamento: %s\n",
               wdt_mgr_nome_etapa(s1 & 0xFF));
        printf("!!! [WDT] Etapa do nucleo 1 no travamento: %s\n\n",
               wdt_mgr_nome_etapa((s1 >> 8) & 0xFF));
    } else {
        contador = 0;  /* energização normal ou reset pelo botão/RUN */
    }

    watchdog_hw->scratch[0] = (WDT_MAGIC << 16) | (contador & 0xFFFFu);
    watchdog_hw->scratch[1] = ETAPA_BOOT;

    /* pause_on_debug = true: não reinicia enquanto você estiver parado
     * num breakpoint com o depurador (SWD). */
    watchdog_enable(timeout_ms, true);
    printf("[WDT] Watchdog habilitado: %lu ms\n", (unsigned long)timeout_ms);
}

wdt_etapa_t wdt_mgr_etapa_travada_core0(void) {
    return s_etapa_travada_c0;
}

bool wdt_mgr_reiniciou_por_watchdog(void) {
    return s_reiniciou_wdt;
}

uint32_t wdt_mgr_contador_resets(void) {
    return watchdog_hw->scratch[0] & 0xFFFFu;
}

void wdt_mgr_heartbeat_core1(void) {
    s_core1_heartbeat_ms = agora_ms();
}

void wdt_mgr_monitorar_core1(bool ativo) {
    s_core1_heartbeat_ms = agora_ms();
    s_monitorar_core1 = ativo;
}

void wdt_mgr_service(void) {
    if (s_monitorar_core1) {
        uint32_t silencio = agora_ms() - s_core1_heartbeat_ms;
        if (silencio > WDT_CORE1_SILENCIO_MAX_MS) {
            /* Núcleo 1 parou de responder: NÃO alimenta. O watchdog vai
             * estourar e reiniciar o chip. */
            if (!s_aviso_core1_dado) {
                printf("[WDT] Nucleo 1 sem batimento ha %lu ms — deixando o watchdog reiniciar\n",
                       (unsigned long)silencio);
                s_aviso_core1_dado = true;
            }
            return;
        }
    }
    watchdog_update();
}

/* Os dois núcleos escrevem no mesmo registrador, cada um no seu byte.
 * hw_clear_bits/hw_set_bits usam os aliases atômicos do barramento, então
 * um núcleo nunca sobrescreve o byte do outro (sem precisar de mutex). */
void wdt_mgr_etapa_core0(wdt_etapa_t etapa) {
    hw_clear_bits(&watchdog_hw->scratch[1], 0xFFu);
    hw_set_bits(&watchdog_hw->scratch[1], (uint32_t)etapa & 0xFFu);
}

void wdt_mgr_etapa_core1(wdt_etapa_t etapa) {
    hw_clear_bits(&watchdog_hw->scratch[1], 0xFF00u);
    hw_set_bits(&watchdog_hw->scratch[1], ((uint32_t)etapa & 0xFFu) << 8);
}
