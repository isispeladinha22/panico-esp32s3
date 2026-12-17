// main/boards/panico-s3/eyes_led.h
#ifndef _EYES_LED_H_
#define _EYES_LED_H_

#include "led/led.h"

#include <driver/gpio.h>
#include <esp_timer.h>
#include <mutex>

enum class EyeColor {
    kOff,
    kWhite,
    kBlue,
    kRed,
};

enum class EyeAnimMode {
    kNone,
    kBlinkBoth,
    kAlternateBlueRed,
    kWinkRight,
};

class EyesLed : public Led {
public:
    EyesLed(gpio_num_t left_white, gpio_num_t left_blue, gpio_num_t left_red,
            gpio_num_t right_white, gpio_num_t right_blue, gpio_num_t right_red);
    ~EyesLed() override;

    void OnStateChanged() override;
    void OnEmotion(const char* emotion);
    void OnAssistantMessage(const char* text);

    void SetSolid(EyeColor color);
    void StartBlink(EyeColor color, int interval_ms);
    void StartAlternateBlueRed(int interval_ms = 350);
    void TriggerWink(EyeColor base_color = EyeColor::kWhite, int duration_ms = 280);
    void TurnOff();

private:
    void ApplyPairLocked(EyeColor left, EyeColor right);
    void StopAnimTimerLocked();
    void OnAnimTimer();
    static bool ContainsSwearWord(const char* text);

    gpio_num_t left_white_;
    gpio_num_t left_blue_;
    gpio_num_t left_red_;
    gpio_num_t right_white_;
    gpio_num_t right_blue_;
    gpio_num_t right_red_;

    std::mutex mutex_;
    esp_timer_handle_t anim_timer_ = nullptr;
    EyeAnimMode anim_mode_ = EyeAnimMode::kNone;
    EyeColor anim_color_ = EyeColor::kOff;
    bool anim_phase_ = false;
};

#endif // _EYES_LED_H_
