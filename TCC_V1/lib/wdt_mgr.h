/**
 * wdt_mgr.h — Gerenciador do watchdog de hardware (RP2350)
 *
 * Ideia: o watchdog é UM só para o chip inteiro, mas o sistema tem dois
 * núcleos. Se só o núcleo 0 alimentasse o watchdog, um travamento no
 * núcleo 1 (medição + previsão) passaria despercebido. Por isso:
 *
 *   - o núcleo 1 só publica um "batimento" (heartbeat) com o horário;
 *   - o núcleo 0 é o único que chama watchdog_update(), e SÓ alimenta
 *     se o batimento do núcleo 1 for recente.
 *
 * Se qualquer um dos dois travar, o watchdog deixa de ser alimentado e
 * o chip reinicia sozinho. Depois do reboot, wdt_mgr_init() informa se
 * o reset veio do watchdog e em qual etapa cada núcleo estava, usando
 * os registradores scratch (que sobrevivem ao reset do watchdog).
 */
#ifndef WDT_MGR_H
#define WDT_MGR_H

#include <stdbool.h>
#include <stdint.h>

/* Etapas gravadas em scratch para diagnóstico pós-reset */
typedef enum {
    ETAPA_BOOT = 1,
    ETAPA_SD,
    ETAPA_WIFI,
    ETAPA_NTP,
    ETAPA_LOOP,
    ETAPA_BASE44,
    ETAPA_OLED,
    ETAPA_C1_CALIBRACAO,
    ETAPA_C1_MEDICAO,
    ETAPA_C1_PREVISAO,
} wdt_etapa_t;

/* Chamar uma vez, no início do main(). Habilita o watchdog. */
void wdt_mgr_init(uint32_t timeout_ms);

/* true se o boot atual foi causado pelo watchdog (travamento). */
bool wdt_mgr_reiniciou_por_watchdog(void);

/* Quantos resets por watchdog desde a última energização. */
uint32_t wdt_mgr_contador_resets(void);

/* Núcleo 0: alimenta o watchdog (se o núcleo 1 estiver vivo).
 * Pode ser chamada quantas vezes quiser, inclusive dentro de laços de
 * espera longos (WiFi, TLS, NTP). */
void wdt_mgr_service(void);

/* Núcleo 1: avisa que está vivo. Chamar a cada ciclo de medição. */
void wdt_mgr_heartbeat_core1(void);

/* Liga a vigilância do núcleo 1 (chamar logo após lançá-lo). */
void wdt_mgr_monitorar_core1(bool ativo);

/* Marca a etapa atual de cada núcleo (diagnóstico pós-reset). */
void wdt_mgr_etapa_core0(wdt_etapa_t etapa);
void wdt_mgr_etapa_core1(wdt_etapa_t etapa);

const char *wdt_mgr_nome_etapa(uint32_t etapa);

/* Etapa em que o núcleo 0 estava quando o watchdog estourou
 * (0 se o boot não foi causado pelo watchdog). */
wdt_etapa_t wdt_mgr_etapa_travada_core0(void);

#endif /* WDT_MGR_H */
