// SpeechKit edge satellite - Declarative Headless LED-only ESP32-S3 pinout reference.
//
// Targets low-cost screenless voice satellites (e.g. ESP32-S3 DevKit / SuperMini
// paired with an INMP441 I2S microphone, MAX98357A I2S amplifier, tactile push
// button, and WS2812 status LED). Kept decoupled from Kconfig.projbuild until
// display-less and raw-I2S audio_init backends are added alongside ES8311/ES7210.
#pragma once
#include "driver/gpio.h"

#define KBX_BOARD_HEADLESS_LED   1
#define KBX_BOARD_HAS_DISPLAY    0
#define KBX_BOARD_HAS_TOUCH      0
#define KBX_BOARD_HAS_STATUS_LED 1

// Tactile mute / push-to-talk button (active low, internal pull-up)
#define BOOT_BUTTON_GPIO         GPIO_NUM_0
#define KEY_BUTTON_GPIO          GPIO_NUM_14

// Addressable status LED (WS2812 / SK6812) for idle/listening/thinking/speaking cues
#define STATUS_LED_GPIO          GPIO_NUM_48

// Simplex/duplex I2S bus (INMP441 mic + MAX98357A amp)
#define AUDIO_I2S_MCLK           GPIO_NUM_NC
#define AUDIO_I2S_BCLK           GPIO_NUM_4
#define AUDIO_I2S_LRCK           GPIO_NUM_5
#define AUDIO_I2S_DOUT           GPIO_NUM_6   // speaker data out (MAX98357A DIN)
#define AUDIO_I2S_DIN            GPIO_NUM_7   // mic data in (INMP441 SD)
#define AUDIO_PA_CTRL            GPIO_NUM_15  // optional amp SD/enable pin

// No display/codec I2C bus on minimal INMP441 + MAX98357A builds.
#define SYS_I2C_SDA              GPIO_NUM_NC
#define SYS_I2C_SCL              GPIO_NUM_NC

#define KBX_SPK_CODEC_VOLUME     70
#define KBX_CUE_AMP              8000.0f
#define KBX_MAX_LOCAL_TIMERS     4
#ifdef CONFIG_UAC_SAMPLE_RATE
#define UAC_SAMPLE_RATE          CONFIG_UAC_SAMPLE_RATE
#else
#define UAC_SAMPLE_RATE          16000
#endif
