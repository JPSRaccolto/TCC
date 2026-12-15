/**
 * sd_logger.h — Backup em cartão microSD via biblioteca FatFs_SPI
 * (a mesma do seu repositório MPU_SD, aqui usada só para gravar CSV).
 */
#ifndef SD_LOGGER_H
#define SD_LOGGER_H

#include <stdbool.h>
#include <stdint.h>
#include "previsao.h"

/* Monta o cartão e cria/abre o arquivo CSV, escrevendo o cabeçalho
 * se o arquivo ainda não existir. Retorna true se pronto para logar. */
bool sd_logger_init(void);

/* Grava uma linha de amostra no CSV.
 * i_a[3]: corrente RMS por fase (A); i_n: neutro (NAN = não medido)
 * v_v[3]: tensão por fase (V), NAN = fase sem sensor (campo vazio)
 * s_va[3], s_total_va: potência aparente (VA), já calculada no núcleo 1 */
void sd_logger_write(uint32_t timestamp_ms, const float i_a[3], float i_n,
                     const float v_v[3], const float s_va[3], float s_total_va);

/* Acrescenta uma linha em SD_PREV_FILENAME com a previsão do intervalo.
 * Abre/fecha o arquivo a cada chamada (é só uma vez por intervalo). */
void sd_logger_write_previsao(const previsao_resultado_t *r);

/* Fecha o arquivo e desmonta o cartão com segurança. */
void sd_logger_close(void);

/* Retorna true se o cartão está montado e pronto. */
bool sd_logger_is_mounted(void);

/* Retorna true se o arquivo está aberto para gravação. */
bool sd_logger_is_logging(void);

/* Desmonta o cartão SD de forma segura. Retorna true se bem-sucedido. */
bool sd_logger_unmount(void);

/* Monta o cartão SD novamente. Retorna true se bem-sucedido. */
bool sd_logger_mount(void);

#endif /* SD_LOGGER_H */
