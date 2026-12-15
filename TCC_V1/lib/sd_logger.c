/**
 * sd_logger.c — gravação contínua em CSV no microSD (backup),
 * usando a biblioteca FatFs_SPI do seu repositório MPU_SD.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "ff.h"
#include "diskio.h"
#include "f_util.h"
#include "hw_config.h"
#include "config.h"
#include "sd_logger.h"
#include "pico/aon_timer.h"
#include "pico/util/datetime.h"
#include "pico/stdio.h"
#include "spi.h"

static const char CSV_HEADER[] =
    "timestamp_ms,data,hora,I_L1_A,I_L2_A,I_L3_A,I_N_A,"
    "V_F1_V,V_F2_V,V_F3_V,S_L1_VA,S_L2_VA,S_L3_VA,S_total_VA\n";
/* V_F2_V / V_F3_V ficam VAZIOS quando a fase não tem ZMPT101B; nesse
 * caso S_L2/S_L3 foram estimadas com a tensão da F1. */

static const char CSV_HEADER_PREV[] =
    "data_hora_fim,intervalo_s,amostras,real_kVA,prev_1_kVA,prev_2_kVA,"
    "prev_3_kVA,prev_4_kVA,mae_modelo_kVA,mae_ingenuo_kVA,aquecido\n";

static FATFS s_fatfs;
static FIL   s_file;
static bool  s_mounted = false;
static bool  s_file_open = false;

bool sd_logger_init(void) {
    /* O driver SPI do cartao SD (FatFs_SPI) usa por padrao DMA_IRQ_0 com
     * handler exclusivo (irq_set_exclusive_handler). O driver WiFi do
     * Pico W (cyw43_arch) TAMBEM usa DMA_IRQ_0 internamente para a
     * comunicacao SPI/PIO com o chip CYW43439. Como os dois registram
     * handler exclusivo na mesma IRQ, quem inicializa por ULTIMO trava
     * (nao importa a ordem WiFi->SD ou SD->WiFi). A solucao e mover o
     * SD para DMA_IRQ_1, que fica livre. Precisa ser chamado ANTES do
     * primeiro acesso ao cartao (f_mount), que e quando o spi_init()
     * interno roda e reivindica a IRQ. */
    set_spi_dma_irq_channel(true, true);  /* true = usa DMA_IRQ_1 */

    printf("[SD] Antes de f_mount()...\n");
    
    FRESULT fr = f_mount(&s_fatfs, "0:", 1);
    printf("[SD] f_mount() retornou\n");
    stdio_flush();
    if (fr != FR_OK) {
        printf("[SD] Falha ao montar cartao: %s (%d)\n", FRESULT_str(fr), fr);
        return false;
    }
    s_mounted = true;

    /* Verifica se o arquivo já existe para decidir se escreve cabeçalho */
    FILINFO fno;
    bool arquivo_existe = (f_stat(SD_LOG_FILENAME, &fno) == FR_OK);

    fr = f_open(&s_file, SD_LOG_FILENAME, FA_WRITE | FA_OPEN_APPEND);
    if (fr != FR_OK) {
        printf("[SD] Falha ao abrir %s: %s (%d)\n", SD_LOG_FILENAME, FRESULT_str(fr), fr);
        return false;
    }
    s_file_open = true;

    if (!arquivo_existe) {
        /* mesmo cabeçalho no boot e ao remontar pelo botão (antes eram
         * diferentes e as colunas do CSV ficavam desalinhadas) */
        UINT bw;
        f_write(&s_file, CSV_HEADER, strlen(CSV_HEADER), &bw);
        f_sync(&s_file);
    }

    printf("[SD] Pronto. Gravando em %s\n", SD_LOG_FILENAME);
    return true;
}

static void data_hora(char *data_str, size_t ld, char *hora_str, size_t lh, uint32_t epoch) {
    time_t t = (time_t)epoch;
    struct tm tm_info;
    gmtime_r(&t, &tm_info);
    snprintf(data_str, ld, "%02d/%02d/%04d",
             tm_info.tm_mday, tm_info.tm_mon + 1, tm_info.tm_year + 1900);
    snprintf(hora_str, lh, "%02d:%02d:%02d",
             tm_info.tm_hour, tm_info.tm_min, tm_info.tm_sec);
}

/* float -> texto, ou campo vazio se NaN (fase sem sensor) */
static void fmt_ou_vazio(char *dst, size_t len, float v, int casas) {
    if (isnan(v)) dst[0] = '\0';
    else snprintf(dst, len, "%.*f", casas, (double)v);
}

void sd_logger_write(uint32_t timestamp_ms, const float i_a[3], float i_n,
                     const float v_v[3], const float s_va[3], float s_total_va) {
    if (!s_file_open) return;

    char data_str[16] = "00/00/0000";
    char hora_str[12] = "00:00:00";
    struct timespec ts;
    if (aon_timer_get_time(&ts)) {
        data_hora(data_str, sizeof(data_str), hora_str, sizeof(hora_str), (uint32_t)ts.tv_sec);
    }

    char in_s[16], v_s[3][16];
    fmt_ou_vazio(in_s, sizeof(in_s), i_n, 4);
    for (int f = 0; f < 3; f++) fmt_ou_vazio(v_s[f], sizeof(v_s[f]), v_v[f], 2);

    char linha[224];
    int n = snprintf(linha, sizeof(linha),
                     "%lu,%s,%s,%.4f,%.4f,%.4f,%s,%s,%s,%s,%.2f,%.2f,%.2f,%.2f\n",
                     (unsigned long)timestamp_ms, data_str, hora_str,
                     i_a[0], i_a[1], i_a[2], in_s,
                     v_s[0], v_s[1], v_s[2],
                     s_va[0], s_va[1], s_va[2], s_total_va);
    if (n <= 0 || n >= (int)sizeof(linha)) return;

    UINT bw;
    FRESULT fr = f_write(&s_file, linha, (UINT)n, &bw);
    if (fr != FR_OK || bw != (UINT)n) {
        printf("[SD] Erro ao escrever linha: %s (%d)\n", FRESULT_str(fr), fr);
        return;
    }
    /* f_sync a cada linha garante os dados no cartão se faltar energia.
     * Custa ~10-50 ms; se quiser poupar o cartão, sincronize a cada N linhas. */
    f_sync(&s_file);
}

void sd_logger_write_previsao(const previsao_resultado_t *r) {
    if (!s_mounted) return;

    FIL f;
    FILINFO fno;
    bool existe = (f_stat(SD_PREV_FILENAME, &fno) == FR_OK);
    if (f_open(&f, SD_PREV_FILENAME, FA_WRITE | FA_OPEN_APPEND) != FR_OK) return;

    UINT bw;
    if (!existe) f_write(&f, CSV_HEADER_PREV, strlen(CSV_HEADER_PREV), &bw);

    char d[16], h[12];
    data_hora(d, sizeof(d), h, sizeof(h), r->epoch_fim_s);
    char linha[200];
    int n = snprintf(linha, sizeof(linha), "%s %s,%lu,%u,%.4f",
                     d, h, (unsigned long)r->intervalo_s, r->n_amostras, r->real_kva);
    for (int k = 0; k < PREV_HORIZONTE && n < (int)sizeof(linha); k++)
        n += snprintf(linha + n, sizeof(linha) - n, ",%.4f", r->prev_kva[k]);
    if (n < (int)sizeof(linha))
        n += snprintf(linha + n, sizeof(linha) - n, ",%.4f,%.4f,%d\n",
                      r->mae_modelo_kva, r->mae_ingenuo_kva, r->aquecido ? 1 : 0);
    if (n > 0 && n < (int)sizeof(linha)) f_write(&f, linha, (UINT)n, &bw);
    f_close(&f);
}

void sd_logger_close(void) {
    if (s_file_open) {
        f_close(&s_file);
        s_file_open = false;
    }
    if (s_mounted) {
        f_unmount("0:");
        s_mounted = false;
    }
}

bool sd_logger_is_mounted(void) {
    return s_mounted;
}

bool sd_logger_is_logging(void) {
    return s_file_open;
}

bool sd_logger_unmount(void) {
    if (s_file_open) {
        f_close(&s_file);
        s_file_open = false;
    }
    if (s_mounted) {
        FRESULT fr = f_unmount("0:");
        if (fr != FR_OK) {
            printf("[SD] Erro ao desmontar: %s (%d)\n", FRESULT_str(fr), fr);
            return false;
        }
        s_mounted = false;
        printf("[SD] Desmontado com sucesso\n");
        return true;
    }
    return true;
}

bool sd_logger_mount(void) {
    if (s_mounted) {
        printf("[SD] Cartao ja esta montado\n");
        return true;
    }

    FRESULT fr = f_mount(&s_fatfs, "0:", 1);
    if (fr != FR_OK) {
        printf("[SD] Falha ao montar cartao: %s (%d)\n", FRESULT_str(fr), fr);
        return false;
    }
    s_mounted = true;

    /* Verifica se o arquivo já existe */
    FILINFO fno;
    bool arquivo_existe = (f_stat(SD_LOG_FILENAME, &fno) == FR_OK);

    fr = f_open(&s_file, SD_LOG_FILENAME, FA_WRITE | FA_OPEN_APPEND);
    if (fr != FR_OK) {
        printf("[SD] Falha ao abrir %s: %s (%d)\n", SD_LOG_FILENAME, FRESULT_str(fr), fr);
        f_unmount("0:");
        s_mounted = false;
        return false;
    }
    s_file_open = true;

    if (!arquivo_existe) {
        /* mesmo cabeçalho no boot e ao remontar pelo botão (antes eram
         * diferentes e as colunas do CSV ficavam desalinhadas) */
        UINT bw;
        f_write(&s_file, CSV_HEADER, strlen(CSV_HEADER), &bw);
        f_sync(&s_file);
    }

    printf("[SD] Pronto. Gravando em %s\n", SD_LOG_FILENAME);
    return true;
}