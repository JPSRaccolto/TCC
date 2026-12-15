/**
 * nucleo1.h — Tudo que roda no núcleo 1 do RP2350:
 *   1) calibração e leitura dos canais (MUX + ADC)  -> medicao.c
 *   2) previsão de demanda (RLS online)             -> previsao.c
 *
 * O núcleo 0 fica com o que é "lento e imprevisível": WiFi/TLS (Base44),
 * NTP, cartão SD, OLED e botões. Assim um envio HTTPS que demora 3 s, ou
 * um f_sync() lento no SD, não atrasa nem distorce a amostragem.
 *
 * Comunicação entre núcleos: duas filas (pico/util/queue.h), que já são
 * seguras entre núcleos (usam spin lock de hardware internamente).
 *   núcleo 1 -> núcleo 0 : g_fila_medicoes  (medicao_msg_t)
 *   núcleo 1 -> núcleo 0 : g_fila_previsoes (previsao_resultado_t)
 */
#ifndef NUCLEO1_H
#define NUCLEO1_H

#include <stdbool.h>
#include <stdint.h>
#include "pico/util/queue.h"
#include "medicao.h"
#include "previsao.h"

#define NUM_FASES     3
#define MAX_CANAIS    8

typedef struct {
    uint32_t t_ms;              /* ms desde o boot */
    uint32_t epoch_s;           /* hora local (AON timer) */
    float    i_a[NUM_FASES];    /* corrente RMS por fase (A) */
    float    i_n_a;             /* corrente de neutro (A), NAN se não medida */
    float    v_v[NUM_FASES];    /* tensão RMS por fase (V), NAN = fase sem sensor */
    float    v_ref_v;           /* tensão da F1, usada como estimativa nas fases sem sensor */
    float    s_va[NUM_FASES];   /* potência aparente por fase (VA) */
    float    s_total_va;
    uint8_t  n_canais;
    leitura_t bruto[MAX_CANAIS]; /* leitura crua de cada canal (debug) */
} medicao_msg_t;

extern queue_t g_fila_medicoes;
extern queue_t g_fila_previsoes;

/* Cria as filas e lança o núcleo 1 (que começa calibrando). */
void nucleo1_iniciar(void);

/* true depois que o núcleo 1 terminou a calibração. */
bool nucleo1_calibrado(void);

/* Tabela de canais (somente leitura no núcleo 0, para imprimir nomes). */
const canal_t *nucleo1_canais(int *n);

#endif /* NUCLEO1_H */
