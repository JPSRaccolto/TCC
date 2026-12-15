/**
 * previsao.h — Previsão de demanda (consumo de carga) embarcada
 *
 * Modelo: regressão linear autorregressiva com variáveis de calendário,
 * treinada ONLINE (no próprio microcontrolador) por Mínimos Quadrados
 * Recursivos (RLS) com fator de esquecimento.
 *
 *   ŷ(t+1) = θ0 + θ1·y(t) + ... + θP·y(t−P+1)      (passado recente)
 *            + θd·y(t+1−1dia)                        (mesmo horário ontem)
 *            + θs1·sin(2πh/24) + θc1·cos(2πh/24)     (ciclo diário)
 *            + θs2·sin(4πh/24) + θc2·cos(4πh/24)     (2 picos por dia)
 *
 * y = demanda média (kVA) de cada intervalo (ex.: 15 min, como a
 *     demanda faturada pela distribuidora); h = hora do dia do alvo.
 *
 * Por que RLS e não uma rede neural?
 *  - aprende sozinho, a cada intervalo, sem treino prévio no PC;
 *  - se adapta se a carga mudar (fator de esquecimento λ);
 *  - custo: ~(P+6)² ≈ 150 multiplicações por intervalo — microssegundos
 *    num Cortex-M33 com FPU; memória: ~1 KB + 8 bytes por intervalo do
 *    dia (96 intervalos de 15 min = 768 B; 1440 de 1 min = 11 KB).
 *  - é interpretável (dá para mostrar os coeficientes θ na monografia).
 *
 * Para comparação justa, o módulo também calcula o erro do modelo
 * ingênuo de "persistência" (ŷ(t+1) = y(t)). Se o RLS não bater a
 * persistência, o modelo não está agregando nada — vale relatar isso.
 */
#ifndef PREVISAO_H
#define PREVISAO_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"

typedef struct {
    uint32_t epoch_fim_s;            /* fim do intervalo que acabou de fechar (hora local) */
    uint32_t intervalo_s;            /* duração de cada intervalo */
    float    real_kva;               /* demanda média observada no intervalo fechado */
    float    prev_kva[PREV_HORIZONTE]; /* previsão para os próximos H intervalos */
    float    mae_modelo_kva;         /* erro absoluto médio (1 passo) do modelo */
    float    mae_ingenuo_kva;        /* idem para persistência ŷ(t+1)=y(t) */
    uint32_t n_intervalos;           /* intervalos fechados desde o boot */
    uint16_t n_amostras;             /* amostras usadas no intervalo fechado */
    bool     aquecido;               /* já tem histórico suficiente (≥ P intervalos) */
} previsao_resultado_t;

void previsao_init(void);

/* Alimenta com uma amostra instantânea de potência aparente total (VA)
 * e o horário local (epoch, em segundos). Retorna true quando um
 * intervalo fechou — nesse caso *out recebe a nova previsão. */
bool previsao_adicionar_amostra(float s_total_va, uint32_t epoch_s,
                                previsao_resultado_t *out);

/* Copia os coeficientes atuais (para imprimir/registrar). n = PREV_N_FEAT */
void previsao_coeficientes(float *theta_out);

#define PREV_N_FEAT (PREV_ORDEM_AR + 6)

#endif /* PREVISAO_H */
