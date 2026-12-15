/**
 * config.h — Analisador de Qualidade de Energia
 * Raspberry Pi Pico 2 W — Pico SDK 2.x
 *
 * Ponto único de configuração de pinos e parâmetros de calibração.
 * Todos os valores marcados "[TESTADO]" vêm literalmente dos seus
 * arquivos multiplexador.c / ZMPT101B_teste.c / ZMPT101B.h (já
 * validados em protoboard) e NÃO foram alterados.
 *
 * Os valores marcados "[ESQUEMÁTICO]" foram lidos das imagens do
 * KiCad que você enviou.
 *
 * Os valores marcados "[VERIFICAR]" são minha melhor interpretação
 * do esquemático, mas a serigrafia/trilha física não estava 100%
 * legível na imagem — confirme com multímetro/continuidade antes
 * de energizar o cartão SD. Ver nota detalhada abaixo.
 */

#ifndef CONFIG_H
#define CONFIG_H

/* ═══════════════════════════════════════════════════════════════════════
 * ADC — leitura analógica compartilhada (corrente + tensão via MUX)
 * [ESQUEMÁTICO] Único pino ADC ligado no seu projeto: GPIO26 (ADC0),
 * rotulado "Saida" no desenho — é o COM do CD74HC4067 chegando na Pico.
 * ═══════════════════════════════════════════════════════════════════════ */
#define ADC_PIN          26
#define ADC_CHANNEL       0
#define ADC_VREF          3.3f
#define ADC_RESOLUTION   4095.0f
#define ADC_TO_VOLTS     (ADC_VREF / ADC_RESOLUTION)

/* ═══════════════════════════════════════════════════════════════════════
 * MUX CD74HC4067 — seleção de canal
 * [ESQUEMÁTICO] S0=GP21, S1=GP20, S2=GP19, S3=GP18 (lido nos rótulos
 * ao lado dos pinos físicos 24-27 da Pico no seu desenho).
 * Repare que esses NÃO são os mesmos pinos usados no seu multiplexador.c
 * de bancada (que usava GP2-GP5) — ajustados aqui para bater com o
 * esquemático final da placa.
 * ═══════════════════════════════════════════════════════════════════════ */
#define MUX_S0_PIN        21
#define MUX_S1_PIN        20
#define MUX_S2_PIN        19
#define MUX_S3_PIN        18
#define MUX_SETTLE_MS       5   /* [TESTADO] tempo de estabilização do MUX */

/* ── Canais do MUX usados neste projeto ──────────────────────────────
 * C0-C2: corrente das fases L1/L2/L3 (SCT013 + burden + bias)
 * C3   : corrente do neutro N        (SCT013 + burden + bias)
 * C4   : tensão de rede (ZMPT101B)
 * Ajuste os números de canal (0-15) conforme os terminais E1-E16
 * realmente usados na sua placa MUX (J1/E1..E16 no esquemático).
 * ═══════════════════════════════════════════════════════════════════════ */
#define MUX_CH_L1         9
#define MUX_CH_L2         8
#define MUX_CH_L3         11
//#define MUX_CH_N          10
#define MUX_CH_VOLTAGE    14   /* ZMPT101B da fase F1 (V1) */

/* ── Tensão por fase ────────────────────────────────────────────────
 * Hoje só existe UM ZMPT101B, ligado na fase F1. As fases F2 e F3 NÃO
 * têm sensor de tensão. Se um dia você instalar mais ZMPT101B, basta
 * descomentar a linha da fase e pôr o canal livre do MUX — o resto do
 * código (núcleo 1, SD, OLED e Base44) passa a usar a tensão medida.
 * Canais livres no CD74HC4067 hoje: 0-7, 10, 12, 13, 15.
 */
// #define MUX_CH_V2      12   /* ZMPT101B da fase F2 */
// #define MUX_CH_V3      13   /* ZMPT101B da fase F3 */

/* O que fazer com a tensão das fases SEM sensor:
 *  0 -> envia "voltage_v": null ao Base44 (honesto: "não medido").
 *       O site precisa aceitar voltage_v vazio (campo não obrigatório)
 *       e mostrar "—" nesse caso.
 *  1 -> replica a tensão da F1 (comportamento antigo). Só é razoável se
 *       você declarar no TCC que assume sistema equilibrado.
 * Para a POTÊNCIA (SD, OLED, previsão) as fases sem sensor sempre usam
 * a tensão da F1 como estimativa — isso fica registrado no SD. */
#define BASE44_REPLICAR_TENSAO_F1   0

/* ═══════════════════════════════════════════════════════════════════════
 * SCT013 — parâmetros de corrente [TESTADO] (multiplexador.c v4)
 * ═══════════════════════════════════════════════════════════════════════ */
#define CT_TURNS_RATIO    2000.0f
#define CT_BURDEN_OHMS      32.34f
#define CT_CURRENT_SCALE  (CT_TURNS_RATIO / CT_BURDEN_OHMS)  /* ~61.8 A/V */

#define CT_NOISE_SIGMA_FACTOR  2.0f
#define CT_NOISE_FLOOR_V       0.005f   /* 50 mV RMS -> piso mínimo detectável */

/* ═══════════════════════════════════════════════════════════════════════
 * ZMPT101B — parâmetros de tensão [TESTADO] (ZMPT101B.h)
 * ═══════════════════════════════════════════════════════════════════════ */
#define ZMPT_CALIBRATION_FACTOR   912.64f  /* V_rede / V_adc_rms */
#define ZMPT_NOISE_THRESHOLD      0.02f     /* V ADC-RMS (~117 V na rede) - aumentado para evitar ruído */

/* ═══════════════════════════════════════════════════════════════════════
 * Amostragem AC/DC [TESTADO] — 2000 amostras/s, ciclos inteiros de 60 Hz
 * ═══════════════════════════════════════════════════════════════════════ */
#define GRID_HZ             60
#define GRID_VOLTAGE_V     220.0f     /* usado só como fallback/print;
                                          a tensão real agora vem do ZMPT */
#define SAMPLE_DELAY_US    500
#define N_SAMPLES_AC       200    /* 200 x 0,5 ms = 100 ms = 6 ciclos de 60 Hz */
#define N_SAMPLES_DC       333    /* 10 ciclos x ~33 amostras/ciclo        */

#define READ_INTERVAL_MS   500

/* Tempo de espera após a calibração terminar, antes do sistema começar
 * a operar normalmente (exibir/gravar). Dá tempo do MUX e dos sensores
 * assentarem depois da troca de canal durante a calibração. */
#define CALIBRATION_SETTLE_MS  3000

/* ═══════════════════════════════════════════════════════════════════════
 * Display OLED SSD1306 (DM-OLED096-636) — [ESQUEMÁTICO]
 * SDA=GP2, SCL=GP3, I2C1, endereço padrão 0x3C
 * ═══════════════════════════════════════════════════════════════════════ */
#define OLED_I2C_PORT     i2c1
#define OLED_SDA_PIN       2
#define OLED_SCL_PIN       3
#define OLED_I2C_ADDR      0x3C
#define OLED_I2C_BAUD      (400 * 1000)

/* ═══════════════════════════════════════════════════════════════════════
 * Cartão microSD (FatFs_SPI) — [VERIFICAR]
 *
 * No esquemático, o conector J4 (6 vias) sai da região dos pinos
 * GPIO10-GPIO13 da Pico até o módulo SD (CS + 3 sinais + 3V3 + GND).
 * GPIO10-13 são os pinos nativos do periférico SPI1 do RP2040
 * (SPI1 SCK=GP10, TX/MOSI=GP11, RX/MISO=GP12, CSn=GP13), então a
 * distribuição abaixo é a que faz sentido eletricamente — mas a
 * imagem não deixa 100% claro qual fio físico é qual sinal.
 *
 * ANTES DE LIGAR O CARTÃO SD: confirme com continuímetro no seu KiCad
 * (ou no PCB) que:
 *   GPIO10 -> SCK do módulo SD
 *   GPIO11 -> MOSI (DI) do módulo SD
 *   GPIO12 -> MISO (DO) do módulo SD
 *   GPIO9 -> CS do módulo SD
 * Se estiver diferente, basta corrigir os 4 defines abaixo — o
 * restante do código (sd_logger.c) não precisa mudar.
 * ═══════════════════════════════════════════════════════════════════════ */
#define SD_SPI_PORT       spi1
#define SD_SPI_SCK_PIN    10
#define SD_SPI_MOSI_PIN   11
#define SD_SPI_MISO_PIN   12
#define SD_SPI_CS_PIN     9
#define SD_SPI_BAUD_HZ    (400 * 1000)  /* pode reduzir se der erro de leitura */

/* ═══════════════════════════════════════════════════════════════════════
 * Botões — controle de interface
 * [ESQUEMÁTICO] Button 1 (navegação) = GP0, Button 2 (Mount/Unmount) = GP1
 * ═══════════════════════════════════════════════════════════════════════ */
#define BUTTON_NEXT_PIN      0    /* Botão para próxima página */
#define BUTTON_MOUNT_PIN     1    /* Botão para montar/desmontar SD */
#define BUTTON_DEBOUNCE_MS  20    /* Debounce agressivo para melhor resposta */
#define BUTTON_HOLD_MS    1000    /* Tempo para considerar hold */

/* Arquivo novo porque as colunas mudaram (tensão por fase); assim o
 * CSV antigo não fica com dois formatos misturados. */
#define SD_LOG_FILENAME   "qualidade_energia_v2.csv"
#define SD_PREV_FILENAME  "previsao_demanda.csv"
#define SD_LOG_INTERVAL_MS 1000   /* grava uma linha por segundo */

/* ═══════════════════════════════════════════════════════════════════════
 * Credenciais (WiFi + Base44) — ficam em lib/secrets.h, que NÃO vai
 * para o GitHub (.gitignore). Copie lib/secrets_example.h para
 * lib/secrets.h e preencha.
 * ═══════════════════════════════════════════════════════════════════════ */
#include "secrets.h"

/* ═══════════════════════════════════════════════════════════════════════
 * Base44 — API HTTPS para envio das leituras (PhaseReading)
 * ═══════════════════════════════════════════════════════════════════════ */
#define BASE44_HOST              "tccjpsr.base44.app"
#define BASE44_SEND_INTERVAL_MS  10000  /* envia a cada 10 s */
#define BASE44_TIMEOUT_MS        12000  /* precisa ser < WDT_TIMEOUT_MS */
#define BASE44_WIFI_RETRY_MS     30000  /* tenta reconectar o WiFi a cada 30 s */
/* O AON timer guarda hora de Brasília; o timestamp vai em ISO 8601
 * com o fuso explícito, senão o Base44 interpreta como UTC (3 h de erro). */
#define BASE44_FUSO              "-03:00"

/* Envia as previsões para uma entidade "LoadForecast" no Base44.
 * Deixe 0 até criar a entidade no site (senão o POST volta 404). */
#define BASE44_ENVIAR_PREVISAO   0

/* ═══════════════════════════════════════════════════════════════════════
 * Watchdog
 * RP2350: máximo ~16,7 s. Todo laço de espera do núcleo 0 (WiFi, TLS,
 * NTP) chama wdt_mgr_service(), então 8 s sobra com folga para o laço
 * principal, mas pega travamentos de verdade.
 * ═══════════════════════════════════════════════════════════════════════ */
#define WDT_TIMEOUT_MS             8000
/* Se o núcleo 1 ficar este tempo sem dar sinal de vida, o núcleo 0 para
 * de alimentar o watchdog. Um ciclo de medição leva ~1,2 s. */
#define WDT_CORE1_SILENCIO_MAX_MS  5000

/* ═══════════════════════════════════════════════════════════════════════
 * Previsão de demanda (núcleo 1) — ver previsao.h
 * ═══════════════════════════════════════════════════════════════════════ */
/* Duração de cada intervalo de demanda.
 *   900 s = 15 min -> padrão da demanda medida pelas distribuidoras.
 *                     USE ESTE no sistema de verdade.
 *    60 s = 1 min  -> só para a bancada: dá para ver o modelo aprendendo
 *                     em poucos minutos. Em 1 min a carga quase não muda
 *                     de um intervalo para o outro, então a persistência
 *                     é difícil de bater (ver tools/teste_previsao_pc.c). */
#ifndef PREV_INTERVALO_S
#define PREV_INTERVALO_S      60
#endif
#define PREV_ORDEM_AR          4   /* quantos intervalos passados o modelo usa */
#define PREV_HORIZONTE         4   /* quantos intervalos à frente ele prevê */
#define PREV_MIN_AMOSTRAS     10   /* mínimo de amostras p/ um intervalo valer */
#define PREV_RLS_LAMBDA   0.999f   /* esquecimento: memória ≈ 1/(1-λ) = 1000 intervalos (~10 dias a 15 min) */
#define PREV_RLS_DELTA     100.0f  /* P inicial = δ·I */
#define PREV_RLS_TRACO_MAX 1.0e4f  /* anti-windup de P */
#define PREV_ALFA_ERRO     0.05f   /* suavização do MAE (média móvel exponencial) */

#endif /* CONFIG_H */
