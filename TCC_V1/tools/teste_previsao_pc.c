/**
 * teste_previsao_pc.c — testa o previsao.c NO COMPUTADOR, sem a placa.
 *
 * Modo 1 (sintético): gera uma carga residencial artificial (perfil diário
 * + ruído + eletrodomésticos ligando/desligando) e mostra se o modelo
 * erra menos que a persistência.
 *
 * Modo 2 (dados reais): lê o CSV gravado no SD (qualidade_energia_v2.csv)
 * e reproduz as amostras no mesmo código que roda no núcleo 1.
 *
 * Compilar (na pasta TCC_V1):
 *   gcc -O2 -Ilib -DPREV_INTERVALO_S=900 tools/teste_previsao_pc.c lib/previsao.c -lm -o teste
 *   ./teste                       (sintético)
 *   ./teste qualidade_energia_v2.csv   (dados do SD)
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "previsao.h"

static double randn(void) {
    double u1 = (rand() + 1.0) / (RAND_MAX + 2.0), u2 = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

/* perfil diário típico (kVA) */
static double perfil(double h) {
    double base = 0.4;
    base += 1.6 * exp(-pow((h - 7.5) / 1.0, 2));    /* manhã: chuveiro/café */
    base += 0.6 * exp(-pow((h - 12.5) / 1.2, 2));   /* almoço */
    base += 2.4 * exp(-pow((h - 19.5) / 1.8, 2));   /* noite */
    return base;
}

static void relatorio(uint32_t n, double se_m, double se_i, double sa_m, double sa_i) {
    printf("\nIntervalos avaliados: %u (PREV_INTERVALO_S = %d s)\n", n, PREV_INTERVALO_S);
    printf("MAE  modelo RLS   : %.4f kVA\n", sa_m / n);
    printf("MAE  persistência : %.4f kVA\n", sa_i / n);
    printf("RMSE modelo RLS   : %.4f kVA\n", sqrt(se_m / n));
    printf("RMSE persistência : %.4f kVA\n", sqrt(se_i / n));
    printf("Ganho sobre persistência (MAE): %.1f %%\n", 100.0 * (1.0 - sa_m / sa_i));
    float th[PREV_N_FEAT];
    previsao_coeficientes(th);
    printf("theta final:");
    for (int i = 0; i < PREV_N_FEAT; i++) printf(" %.3f", th[i]);
    printf("\n");
}

int main(int argc, char **argv) {
    previsao_init();
    previsao_resultado_t r;
    float prev_anterior = NAN, real_anterior = NAN;
    double se_m = 0, se_i = 0, sa_m = 0, sa_i = 0;
    uint32_t n = 0;

    #define AVALIA() do { \
        if (r.aquecido && !isnan(prev_anterior)) { \
            double em = r.real_kva - prev_anterior, ei = r.real_kva - real_anterior; \
            se_m += em*em; se_i += ei*ei; sa_m += fabs(em); sa_i += fabs(ei); n++; } \
        prev_anterior = r.prev_kva[0]; real_anterior = r.real_kva; } while (0)

    if (argc > 1) {
        FILE *f = fopen(argv[1], "r");
        if (!f) { perror(argv[1]); return 1; }
        char linha[512];
        if (!fgets(linha, sizeof(linha), f)) return 1;  /* cabeçalho */
        while (fgets(linha, sizeof(linha), f)) {
            /* timestamp_ms,data,hora,...,S_total_VA (última coluna) */
            int d, mo, a, h, mi, s;
            char *c1 = strchr(linha, ',');
            if (!c1 || sscanf(c1 + 1, "%d/%d/%d,%d:%d:%d", &d, &mo, &a, &h, &mi, &s) != 6) continue;
            char *ult = strrchr(linha, ',');
            float s_va = strtof(ult + 1, NULL);
            struct tm tm = { .tm_year = a - 1900, .tm_mon = mo - 1, .tm_mday = d,
                             .tm_hour = h, .tm_min = mi, .tm_sec = s };
            uint32_t epoch = (uint32_t)timegm(&tm);
            if (previsao_adicionar_amostra(s_va, epoch, &r)) AVALIA();
        }
        fclose(f);
    } else {
        srand(42);
        const int dias = 21;
        double ruido = 0.0, aparelho = 0.0;
        double chuveiro_ini = 0;            /* horário do banho muda um pouco por dia */
        uint32_t t0 = 1767225600u;          /* 2026-01-01 00:00 */
        for (uint32_t t = 0; t < dias * 86400u; t += 1) {   /* 1 amostra/s */
            double h = fmod(t / 3600.0, 24.0);
            if (t % 86400u == 0) chuveiro_ini = 6.8 + 0.5 * randn() * 0.5;
            ruido = 0.999 * ruido + 0.01 * randn();
            /* aparelho de 1,2 kVA (geladeira/ferro/micro-ondas): liga com
             * mais probabilidade de dia que de madrugada */
            double p_liga = (h > 6 && h < 23) ? 1.0 / 2000 : 1.0 / 20000;
            if ((double)rand() / RAND_MAX < (aparelho > 0 ? 1.0 / 1500 : p_liga))
                aparelho = (aparelho > 0) ? 0.0 : 1.2;
            double chuveiro = (h > chuveiro_ini && h < chuveiro_ini + 0.25) ? 4.5 : 0.0;
            double kva = perfil(h) + ruido + aparelho + chuveiro;
            if (kva < 0) kva = 0;
            if (previsao_adicionar_amostra((float)(kva * 1000.0), t0 + t, &r)) AVALIA();
        }
    }
    if (n == 0) { printf("Nenhum intervalo avaliado.\n"); return 1; }
    relatorio(n, se_m, se_i, sa_m, sa_i);
    return 0;
}
