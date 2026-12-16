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

class EyesLed : public Led {
public:
    EyesLed(gpio_num_t left_white, gpio_num_t left_blue, gpio_num_t left_red,
            gpio_num_t right_white, gpio_num_t right_blue, gpio_num_t right_red);
    ~EyesLed() override;

    void OnStateChanged() override;

    void SetSolid(EyeColor color);
    void StartBlink(EyeColor color, int interval_ms);
    void TurnOff();

private:
    void ApplyOutputsLocked(EyeColor color);
    void StopBlinkTimerLocked();
    void OnBlinkTimer();

    gpio_num_t left_white_;
    gpio_num_t left_blue_;
    gpio_num_t left_red_;
    gpio_num_t right_white_;
    gpio_num_t right_blue_;
    gpio_num_t right_red_;

    std::mutex mutex_;
    esp_timer_handle_t blink_timer_ = nullptr;
    EyeColor blink_color_ = EyeColor::kOff;
    bool blink_phase_on_ = false;
};

#endif // _EYES_LED_H_
