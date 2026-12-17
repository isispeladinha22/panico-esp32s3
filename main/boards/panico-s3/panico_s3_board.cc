// main/boards/panico-s3/panico_s3_board.cc
#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "display/display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "eyes_led.h"

#include <cstring>
#include <esp_log.h>

#define TAG "PanicoS3Board"

class EyesDisplay : public NoDisplay {
public:
    explicit EyesDisplay(EyesLed* eyes) : eyes_(eyes) {}

    bool SetEmotion(const char* emotion) override {
        NoDisplay::SetEmotion(emotion);
        if (eyes_ != nullptr) {
            eyes_->OnEmotion(emotion);
        }
        return true;
    }

    void SetChatMessage(const char* role, const char* content) override {
        NoDisplay::SetChatMessage(role, content);
        if (eyes_ != nullptr && role != nullptr && std::strcmp(role, "assistant") == 0) {
            eyes_->OnAssistantMessage(content);
        }
    }

private:
    EyesLed* eyes_;
};

class PanicoS3Board : public WifiBoard {
private:
    Button boot_button_;
    EyesLed eyes_led_;
    EyesDisplay eyes_display_;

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
    PanicoS3Board()
        : boot_button_(BOOT_BUTTON_GPIO),
          eyes_led_(EYE_LEFT_WHITE_GPIO, EYE_LEFT_BLUE_GPIO, EYE_LEFT_RED_GPIO,
                    EYE_RIGHT_WHITE_GPIO, EYE_RIGHT_BLUE_GPIO, EYE_RIGHT_RED_GPIO),
          eyes_display_(&eyes_led_) {
        InitializeButtons();
        ESP_LOGI(TAG, "Panico S3 headless board initialized");
    }

    Led* GetLed() override {
        return &eyes_led_;
    }

    Display* GetDisplay() override {
        return &eyes_display_;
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
