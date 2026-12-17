// main/boards/panico-s3/panico_s3_board.cc
#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "display/display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "eyes_led.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>
#include <esp_log.h>

#define TAG "PanicoS3Board"

// Software AEC reference wrapper around NoAudioCodecSimplex:
// Captures the scaled playback PCM sent to MAX98357A, resamples it from
// output_sample_rate_ (24 kHz) to input_sample_rate_ (16 kHz), and interleaves
// it as channel R alongside the INMP441 mic channel M ("MR") so ESP-SR AFE
// cancels speaker echo before microWakeWord and voice processing.
class PanicoAecAudioCodec : public NoAudioCodecSimplex {
public:
    PanicoAecAudioCodec(int input_sample_rate, int output_sample_rate,
                        gpio_num_t spk_bclk, gpio_num_t spk_ws, gpio_num_t spk_dout,
                        gpio_num_t mic_sck, gpio_num_t mic_ws, gpio_num_t mic_din)
        : NoAudioCodecSimplex(input_sample_rate, output_sample_rate,
                              spk_bclk, spk_ws, spk_dout,
                              mic_sck, mic_ws, mic_din),
          ref_ring_(kRefRingCapacity, 0) {
        input_reference_ = true;
        input_channels_ = 2;
        mic_tmp_.reserve(512);
        ESP_LOGI(TAG, "Software AEC reference enabled (in=%dHz, out=%dHz, ch=2 MR)",
                 input_sample_rate_, output_sample_rate_);
    }

protected:
    int Write(const int16_t* data, int samples) override {
        if (data != nullptr && samples > 0) {
            PushReference(data, samples);
        }
        return NoAudioCodecSimplex::Write(data, samples);
    }

    int Read(int16_t* dest, int samples) override {
        const int frames = samples / 2;
        if (frames <= 0) {
            return 0;
        }
        if (static_cast<int>(mic_tmp_.size()) < frames) {
            mic_tmp_.resize(static_cast<size_t>(frames));
        }
        const int read_frames = NoAudioCodecSimplex::Read(mic_tmp_.data(), frames);
        if (read_frames <= 0) {
            return 0;
        }

        std::lock_guard<std::mutex> lock(ref_mutex_);
        for (int i = 0; i < read_frames; ++i) {
            int16_t ref_sample = 0;
            if (ref_count_ > 0) {
                ref_sample = ref_ring_[ref_tail_];
                ref_tail_ = (ref_tail_ + 1) % kRefRingCapacity;
                --ref_count_;
            }
            dest[i * 2] = mic_tmp_[static_cast<size_t>(i)];
            dest[i * 2 + 1] = ref_sample;
        }
        return read_frames * 2;
    }

    void EnableOutput(bool enable) override {
        {
            std::lock_guard<std::mutex> lock(ref_mutex_);
            ref_head_ = 0;
            ref_tail_ = 0;
            ref_count_ = 0;
            resample_phase_ = 0;
            if (enable) {
                // Pre-seed 40 ms (640 samples @ 16 kHz) of silence to match TX DMA playback latency
                for (size_t i = 0; i < kRefPreDelaySamples; ++i) {
                    PushReferenceSampleLocked(0);
                }
            }
        }
        NoAudioCodecSimplex::EnableOutput(enable);
    }

private:
    static constexpr size_t kRefRingCapacity = 4096;     // 256 ms @ 16 kHz
    static constexpr size_t kRefMaxBacklog = 2048;       // Keep reference within 128 ms of mic
    static constexpr size_t kRefPreDelaySamples = 640;   // 40 ms DMA alignment delay @ 16 kHz

    void PushReferenceSampleLocked(int16_t sample) {
        if (ref_count_ >= kRefMaxBacklog) {
            // Drop oldest sample so AEC delay stays tightly bounded
            ref_tail_ = (ref_tail_ + 1) % kRefRingCapacity;
            --ref_count_;
        }
        ref_ring_[ref_head_] = sample;
        ref_head_ = (ref_head_ + 1) % kRefRingCapacity;
        ++ref_count_;
    }

    void PushReference(const int16_t* data, int samples) {
        const double vol_norm = static_cast<double>(output_volume_) / 100.0;
        const int32_t gain_q15 = static_cast<int32_t>(std::lround(vol_norm * vol_norm * 32768.0));

        auto scale_sample = [gain_q15](int32_t s) -> int16_t {
            int32_t v = (s * gain_q15) >> 15;
            return static_cast<int16_t>(std::clamp<int32_t>(v, INT16_MIN, INT16_MAX));
        };

        std::lock_guard<std::mutex> lock(ref_mutex_);
        if (output_sample_rate_ == input_sample_rate_) {
            for (int i = 0; i < samples; ++i) {
                PushReferenceSampleLocked(scale_sample(data[i]));
            }
            return;
        }

        // Exact integer fractional-phase downsampler (e.g. 24000 Hz -> 16000 Hz)
        const int out_rate = output_sample_rate_;
        const int in_rate = input_sample_rate_;
        for (int i = 0; i < samples; ++i) {
            resample_phase_ += in_rate;
            if (resample_phase_ >= out_rate) {
                resample_phase_ -= out_rate;
                int32_t interp = data[i];
                if (i > 0 && resample_phase_ > 0) {
                    // Linear blend with previous sample for cleaner high-frequency rolloff
                    interp = (static_cast<int32_t>(data[i - 1]) * resample_phase_ +
                              static_cast<int32_t>(data[i]) * (in_rate - resample_phase_)) /
                             in_rate;
                }
                PushReferenceSampleLocked(scale_sample(interp));
            }
        }
    }

    std::mutex ref_mutex_;
    std::vector<int16_t> ref_ring_;
    std::vector<int16_t> mic_tmp_;
    size_t ref_head_ = 0;
    size_t ref_tail_ = 0;
    size_t ref_count_ = 0;
    int resample_phase_ = 0;
};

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
        static PanicoAecAudioCodec audio_codec(
            AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT,
            AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
        return &audio_codec;
    }
};

DECLARE_BOARD(PanicoS3Board);
