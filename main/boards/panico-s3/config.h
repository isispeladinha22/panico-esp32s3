// main/boards/panico-s3/config.h
#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// Simplex I2S: INMP441 (Mic) + MAX98357A (Amp) on separate I2S buses
#define AUDIO_I2S_METHOD_SIMPLEX

#define AUDIO_I2S_MIC_GPIO_WS   GPIO_NUM_4
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_5
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_6

#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_7
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_15
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_16

// 6 Eye LEDs (3 per eye: White, Blue, Red), 1 GPIO per LED (~220-330 ohm resistor each)
#define EYE_LEFT_WHITE_GPIO     GPIO_NUM_9
#define EYE_LEFT_BLUE_GPIO      GPIO_NUM_10
#define EYE_LEFT_RED_GPIO       GPIO_NUM_11

#define EYE_RIGHT_WHITE_GPIO    GPIO_NUM_12
#define EYE_RIGHT_BLUE_GPIO     GPIO_NUM_13
#define EYE_RIGHT_RED_GPIO      GPIO_NUM_14

// Onboard BOOT button (click to toggle chat / hold on boot for Wi-Fi setup)
#define BOOT_BUTTON_GPIO        GPIO_NUM_0

#endif // _BOARD_CONFIG_H_
