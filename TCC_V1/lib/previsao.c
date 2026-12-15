/**
 * previsao.c — ver previsao.h
 *
 * Roda inteiramente no núcleo 1. Não usa malloc, não usa printf no
 * caminho normal e não toca em nenhum periférico — só matemática em
 * float (FPU de precisão simples do Cortex-M33).
 */
#include <math.h>
#include <string.h>
#include "previsao.h"

#define N PREV_N_FEAT
#define P PREV_ORDEM_AR

/* ---- estado do modelo ---- */
static float s_theta[N];          /* coeficientes */
static float s_P[N][N];           /* matriz de covariância do RLS */

/* ---- histórico de demanda (kVA), s_hist[0] = intervalo mais recente ---- */
static float s_hist[P];
static int   s_n_hist;

/* ---- memória de 24 h: demanda do mesmo horário no dia anterior ----
 * Carga residencial/comercial repete o padrão diário; "o que aconteceu
 * ontem neste horário" costuma ser a variável mais informativa depois
 * do valor mais recente. Guarda um valor por intervalo do dia. */
#define N_DIA (86400 / PREV_INTERVALO_S)
static float   s_dia_val[N_DIA];
static int64_t s_dia_idx[N_DIA];   /* qual intervalo gravou cada posição */

/* ---- acumulador do intervalo corrente ---- */
static int64_t  s_idx_atual = -1; /* índice do intervalo: epoch / PREV_INTERVALO_S */
static double   s_soma_va;
static uint32_t s_n_amostras;

/* ---- avaliação ---- */
static float    s_prev_1passo = NAN; /* previsão feita para o intervalo que vai fechar */
static float    s_mae_modelo  = 0.0f;
static float    s_mae_ingenuo = 0.0f;
static uint32_t s_n_avaliados = 0;
static uint32_t s_n_intervalos = 0;

static void rls_reset(void) {
    memset(s_theta, 0, sizeof(s_theta));
    /* Chute inicial = persistência (θ1 = 1): enquanto o modelo ainda não
     * aprendeu nada, ele se comporta como "amanhã igual a hoje". */
    s_theta[1] = 1.0f;
    memset(s_P, 0, sizeof(s_P));
    for (int i = 0; i < N; i++) s_P[i][i] = PREV_RLS_DELTA;
}

void previsao_init(void) {
    rls_reset();
    s_n_hist = 0;
    for (int i = 0; i < N_DIA; i++) { s_dia_val[i] = 0.0f; s_dia_idx[i] = -1; }
    s_idx_atual = -1;
    s_soma_va = 0.0;
    s_n_amostras = 0;
    s_prev_1passo = NAN;
    s_mae_modelo = s_mae_ingenuo = 0.0f;
    s_n_avaliados = 0;
    s_n_intervalos = 0;
}

void previsao_coeficientes(float *theta_out) {
    memcpy(theta_out, s_theta, sizeof(s_theta));
}

/* Demanda registrada exatamente 1 dia antes do intervalo idx_alvo.
 * Se ainda não existe (primeiro dia, ou buraco), usa 'reserva'. */
static float dia_anterior(int64_t idx_alvo, float reserva) {
    int64_t idx = idx_alvo - N_DIA;
    if (idx < 0) return reserva;
    int pos = (int)(idx % N_DIA);
    return (s_dia_idx[pos] == idx) ? s_dia_val[pos] : reserva;
}

/* Monta o vetor de entrada x:
 *   [1, y(t)..y(t-P+1), y(mesmo horário ontem), sin h, cos h, sin 2h, cos 2h]
 * Duas harmônicas do dia permitem dois picos (manhã e noite). */
static void montar_x(float x[N], const float lags[P], int64_t idx_alvo) {
    x[0] = 1.0f;
    for (int k = 0; k < P; k++) x[1 + k] = lags[k];
    x[P + 1] = dia_anterior(idx_alvo, lags[0]);
    uint32_t meio = (uint32_t)(idx_alvo * PREV_INTERVALO_S) + PREV_INTERVALO_S / 2;
    float h = (float)(meio % 86400u) / 3600.0f;            /* 0..24 */
    float ang = 2.0f * (float)M_PI * h / 24.0f;
    x[P + 2] = sinf(ang);
    x[P + 3] = cosf(ang);
    x[P + 4] = sinf(2.0f * ang);
    x[P + 5] = cosf(2.0f * ang);
}

static float produto(const float a[N], const float b[N]) {
    float acc = 0.0f;
    for (int i = 0; i < N; i++) acc += a[i] * b[i];
    return acc;
}

/* Uma iteração de Mínimos Quadrados Recursivos com esquecimento λ:
 *   k = P·x / (λ + xᵀ·P·x)
 *   θ = θ + k·(y − θᵀx)
 *   P = (P − k·xᵀ·P) / λ                                         */
static void rls_atualizar(const float x[N], float y) {
    float Px[N];
    for (int i = 0; i < N; i++) {
        float acc = 0.0f;
        for (int j = 0; j < N; j++) acc += s_P[i][j] * x[j];
        Px[i] = acc;
    }
    float denom = PREV_RLS_LAMBDA + produto(x, Px);
    if (!(denom > 1e-9f)) { rls_reset(); return; }

    float erro = y - produto(s_theta, x);
    float k[N];
    for (int i = 0; i < N; i++) {
        k[i] = Px[i] / denom;
        s_theta[i] += k[i] * erro;
    }

    const float inv_lambda = 1.0f / PREV_RLS_LAMBDA;
    float traco = 0.0f;
    for (int i = 0; i < N; i++) {
        for (int j = i; j < N; j++) {
            /* P é simétrica: calcula só o triângulo superior e espelha.
             * Isso também evita que erros de arredondamento em float
             * deixem P assimétrica com o tempo. */
            float v = (s_P[i][j] - k[i] * Px[j]) * inv_lambda;
            s_P[i][j] = v;
            s_P[j][i] = v;
        }
        traco += s_P[i][i];
    }

    /* Proteção contra "estouro" de P (windup): quando a carga fica
     * constante por horas (ex.: madrugada sem consumo), x não excita
     * todas as direções e P cresce sem limite por causa do λ < 1.
     * Limitar o traço mantém o modelo estável. */
    if (!isfinite(traco) || traco <= 0.0f) {
        rls_reset();
        return;
    }
    if (traco > PREV_RLS_TRACO_MAX) {
        float esc = PREV_RLS_TRACO_MAX / traco;
        for (int i = 0; i < N; i++)
            for (int j = 0; j < N; j++) s_P[i][j] *= esc;
    }
    for (int i = 0; i < N; i++) {
        if (!isfinite(s_theta[i])) { rls_reset(); return; }
    }
}

/* Previsão recursiva de H passos: cada previsão vira "atraso" da próxima */
static void prever_horizonte(float out[PREV_HORIZONTE], int64_t idx_prox) {
    float lags[P];
    memcpy(lags, s_hist, sizeof(lags));
    for (int h = 0; h < PREV_HORIZONTE; h++) {
        float x[N];
        montar_x(x, lags, idx_prox + h);
        float yh = produto(s_theta, x);
        if (yh < 0.0f) yh = 0.0f;                 /* demanda não é negativa */
        out[h] = yh;
        memmove(&lags[1], &lags[0], (P - 1) * sizeof(float));
        lags[0] = yh;
    }
}

/* Fecha o intervalo s_idx_atual. Retorna true se gerou resultado. */
static bool fechar_intervalo(previsao_resultado_t *out) {
    if (s_n_amostras < PREV_MIN_AMOSTRAS) {
        /* Poucas amostras (ex.: sistema acabou de ligar no meio do
         * intervalo) — não confia na média, descarta. */
        return false;
    }

    float y = (float)(s_soma_va / (double)s_n_amostras) / 1000.0f;  /* VA -> kVA */
    uint32_t epoch_inicio = (uint32_t)(s_idx_atual * PREV_INTERVALO_S);
    s_n_intervalos++;

    /* 1) Avalia a previsão de 1 passo feita no intervalo anterior */
    if (!isnan(s_prev_1passo) && s_n_hist > 0) {
        float e_mod = fabsf(y - s_prev_1passo);
        float e_ing = fabsf(y - s_hist[0]);
        if (s_n_avaliados == 0) {
            s_mae_modelo = e_mod;
            s_mae_ingenuo = e_ing;
        } else {
            s_mae_modelo  += PREV_ALFA_ERRO * (e_mod - s_mae_modelo);
            s_mae_ingenuo += PREV_ALFA_ERRO * (e_ing - s_mae_ingenuo);
        }
        s_n_avaliados++;
    }

    /* 2) Aprende: com o histórico ANTERIOR como entrada e y como alvo */
    if (s_n_hist >= P) {
        float x[N];
        montar_x(x, s_hist, s_idx_atual);
        rls_atualizar(x, y);
    }

    /* 2b) Guarda y na memória de 24 h */
    {
        int pos = (int)(s_idx_atual % N_DIA);
        s_dia_val[pos] = y;
        s_dia_idx[pos] = s_idx_atual;
    }

    /* 3) Empurra y para o histórico */
    memmove(&s_hist[1], &s_hist[0], (P - 1) * sizeof(float));
    s_hist[0] = y;
    if (s_n_hist < P) s_n_hist++;

    /* 4) Prevê os próximos H intervalos */
    out->aquecido = (s_n_hist >= P);
    if (out->aquecido) {
        prever_horizonte(out->prev_kva, s_idx_atual + 1);
    } else {
        for (int h = 0; h < PREV_HORIZONTE; h++) out->prev_kva[h] = y;  /* persistência */
    }
    s_prev_1passo = out->prev_kva[0];

    out->epoch_fim_s     = epoch_inicio + PREV_INTERVALO_S;
    out->intervalo_s     = PREV_INTERVALO_S;
    out->real_kva        = y;
    out->mae_modelo_kva  = s_mae_modelo;
    out->mae_ingenuo_kva = s_mae_ingenuo;
    out->n_intervalos    = s_n_intervalos;
    out->n_amostras      = (uint16_t)(s_n_amostras > 0xFFFF ? 0xFFFF : s_n_amostras);
    return true;
}

bool previsao_adicionar_amostra(float s_total_va, uint32_t epoch_s,
                                previsao_resultado_t *out) {
    if (!isfinite(s_total_va) || s_total_va < 0.0f) return false;

    int64_t idx = (int64_t)(epoch_s / PREV_INTERVALO_S);
    bool gerou = false;

    if (s_idx_atual < 0) {
        s_idx_atual = idx;
    } else if (idx != s_idx_atual) {
        gerou = fechar_intervalo(out);

        if (idx != s_idx_atual + 1) {
            /* Buraco nos dados (sistema parado, relógio ajustado pelo
             * NTP, etc.): os atrasos não são mais consecutivos. Mantém
             * os coeficientes aprendidos, mas recomeça o histórico. */
            s_n_hist = 0;
            s_prev_1passo = NAN;
        }
        s_idx_atual = idx;
        s_soma_va = 0.0;
        s_n_amostras = 0;
    }

    s_soma_va += s_total_va;
    s_n_amostras++;
    return gerou;
}
