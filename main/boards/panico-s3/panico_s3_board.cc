// main/boards/panico-s3/panico_s3_board.cc
#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "eyes_led.h"

#include <esp_log.h>

#define TAG "PanicoS3Board"

class PanicoS3Board : public WifiBoard {
private:
    Button boot_button_;

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

public:
    PanicoS3Board() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializeButtons();
        ESP_LOGI(TAG, "Panico S3 headless board initialized");
    }

    Led* GetLed() override {
        static EyesLed led(
            EYE_LEFT_WHITE_GPIO, EYE_LEFT_BLUE_GPIO, EYE_LEFT_RED_GPIO,
            EYE_RIGHT_WHITE_GPIO, EYE_RIGHT_BLUE_GPIO, EYE_RIGHT_RED_GPIO);
        return &led;
    }

    AudioCodec* GetAudioCodec() override {
        static NoAudioCodecSimplex audio_codec(
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT,
            AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
        return &audio_codec;
    }
};

DECLARE_BOARD(PanicoS3Board);
