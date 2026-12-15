/**
 * nucleo1.c — ver nucleo1.h
 */
#include <math.h>
#include <stdio.h>
#include <time.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/aon_timer.h"

#include "config.h"
#include "nucleo1.h"
#include "wdt_mgr.h"

queue_t g_fila_medicoes;
queue_t g_fila_previsoes;

static volatile bool s_calibrado = false;

/* Ordem livre: cada canal diz a qual fase pertence e o que mede. */
typedef struct {
    canal_t canal;
    int8_t  fase;   /* 0..2 = F1..F3, -1 = neutro */
} canal_fase_t;

static canal_fase_t s_tabela[] = {
    { { .nome = "L1",  .mux_ch = MUX_CH_L1,      .tipo = CANAL_CORRENTE }, 0 },
    { { .nome = "L2",  .mux_ch = MUX_CH_L2,      .tipo = CANAL_CORRENTE }, 1 },
    { { .nome = "L3",  .mux_ch = MUX_CH_L3,      .tipo = CANAL_CORRENTE }, 2 },
#ifdef MUX_CH_N
    { { .nome = "N",   .mux_ch = MUX_CH_N,       .tipo = CANAL_CORRENTE }, -1 },
#endif
    { { .nome = "V1",  .mux_ch = MUX_CH_VOLTAGE, .tipo = CANAL_TENSAO   }, 0 },
#ifdef MUX_CH_V2
    { { .nome = "V2",  .mux_ch = MUX_CH_V2,      .tipo = CANAL_TENSAO   }, 1 },
#endif
#ifdef MUX_CH_V3
    { { .nome = "V3",  .mux_ch = MUX_CH_V3,      .tipo = CANAL_TENSAO   }, 2 },
#endif
};
#define N_TABELA ((int)(sizeof(s_tabela) / sizeof(s_tabela[0])))

/* cópia só com os canal_t, para o núcleo 0 consultar nomes */
static canal_t s_canais_publicos[N_TABELA];

const canal_t *nucleo1_canais(int *n) {
    *n = N_TABELA;
    return s_canais_publicos;
}

bool nucleo1_calibrado(void) {
    return s_calibrado;
}

static uint32_t epoch_local_s(void) {
    struct timespec ts;
    if (aon_timer_get_time(&ts)) return (uint32_t)ts.tv_sec;
    return to_ms_since_boot(get_absolute_time()) / 1000u;  /* sem relógio: usa uptime */
}

/* Coloca na fila; se estiver cheia, descarta a mais antiga (o núcleo 0
 * só precisa da informação mais recente). */
static void fila_por_mais_recente(queue_t *q, const void *item) {
    if (!queue_try_add(q, item)) {
        uint8_t lixo[sizeof(medicao_msg_t) > sizeof(previsao_resultado_t)
                     ? sizeof(medicao_msg_t) : sizeof(previsao_resultado_t)];
        queue_try_remove(q, lixo);
        queue_try_add(q, item);
    }
}

static void espera_com_batimento(uint32_t ms) {
    while (ms > 0) {
        uint32_t passo = ms > 500 ? 500 : ms;
        wdt_mgr_heartbeat_core1();
        sleep_ms(passo);
        ms -= passo;
    }
}

static void core1_main(void) {
    wdt_mgr_heartbeat_core1();
    wdt_mgr_etapa_core1(ETAPA_C1_CALIBRACAO);

    printf("\n[C1] --- CALIBRACAO (nucleo 1) ---\n");
    printf("[C1] Mantenha os SCT013 SEM corrente. O ZMPT101B pode ficar na rede.\n");
    for (int i = 0; i < N_TABELA; i++) {
        medicao_calibrar_canal(&s_tabela[i].canal);
        wdt_mgr_heartbeat_core1();
    }
    for (int i = 0; i < N_TABELA; i++) s_canais_publicos[i] = s_tabela[i].canal;
    printf("[C1] Calibracao concluida. Estabilizando %d ms...\n", CALIBRATION_SETTLE_MS);
    espera_com_batimento(CALIBRATION_SETTLE_MS);

    previsao_init();
    __sync_synchronize();   /* garante que s_canais_publicos já está visível ao núcleo 0 */
    s_calibrado = true;

    while (true) {
        wdt_mgr_heartbeat_core1();
        wdt_mgr_etapa_core1(ETAPA_C1_MEDICAO);

        medicao_msg_t m = {0};
        m.i_n_a = NAN;
        for (int f = 0; f < NUM_FASES; f++) m.v_v[f] = NAN;
        m.n_canais = (uint8_t)(N_TABELA < MAX_CANAIS ? N_TABELA : MAX_CANAIS);

        for (int i = 0; i < N_TABELA; i++) {
            leitura_t l = medicao_ler_canal(&s_tabela[i].canal);
            if (i < MAX_CANAIS) m.bruto[i] = l;
            int8_t fase = s_tabela[i].fase;

            if (s_tabela[i].canal.tipo == CANAL_CORRENTE) {
                if (fase < 0) m.i_n_a = l.valor;
                else          m.i_a[fase] = l.valor;
            } else {
                m.v_v[fase] = l.valor;
            }
            wdt_mgr_heartbeat_core1();
        }

        m.t_ms    = to_ms_since_boot(get_absolute_time());
        m.epoch_s = epoch_local_s();
        m.v_ref_v = m.v_v[0];

        /* Potência aparente: fases sem sensor de tensão usam V1.
         * (S = Vrms·Irms. Não dá para calcular potência ATIVA nem fator
         * de potência porque V e I não são amostrados ao mesmo tempo —
         * o MUX lê um canal de cada vez.) */
        m.s_total_va = 0.0f;
        for (int f = 0; f < NUM_FASES; f++) {
            float v = isnan(m.v_v[f]) ? m.v_ref_v : m.v_v[f];
            m.s_va[f] = v * m.i_a[f];
            m.s_total_va += m.s_va[f];
        }

        fila_por_mais_recente(&g_fila_medicoes, &m);

        wdt_mgr_etapa_core1(ETAPA_C1_PREVISAO);
        previsao_resultado_t r;
        if (previsao_adicionar_amostra(m.s_total_va, m.epoch_s, &r)) {
            fila_por_mais_recente(&g_fila_previsoes, &r);
        }

        espera_com_batimento(READ_INTERVAL_MS);
    }
}

/* A pilha padrão do núcleo 1 no SDK é só 2 KB. printf com float (usado
 * na calibração) + as estruturas locais passam perto disso, e estouro de
 * pilha no núcleo 1 corrompe memória silenciosamente. 8 KB dá folga. */
#define NUCLEO1_PILHA_PALAVRAS 2048
static uint32_t s_pilha_core1[NUCLEO1_PILHA_PALAVRAS];

void nucleo1_iniciar(void) {
    queue_init(&g_fila_medicoes,  sizeof(medicao_msg_t),        4);
    queue_init(&g_fila_previsoes, sizeof(previsao_resultado_t), 4);
    multicore_launch_core1_with_stack(core1_main, s_pilha_core1, sizeof(s_pilha_core1));
}
