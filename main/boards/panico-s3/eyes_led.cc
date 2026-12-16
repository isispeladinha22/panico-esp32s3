// main/boards/panico-s3/eyes_led.cc
#include "eyes_led.h"
#include "application.h"

#include <esp_log.h>

#define TAG "EyesLed"

EyesLed::EyesLed(gpio_num_t left_white, gpio_num_t left_blue, gpio_num_t left_red,
                 gpio_num_t right_white, gpio_num_t right_blue, gpio_num_t right_red)
    : left_white_(left_white),
      left_blue_(left_blue),
      left_red_(left_red),
      right_white_(right_white),
      right_blue_(right_blue),
      right_red_(right_red) {
    const uint64_t pin_mask =
        (1ULL << left_white_) | (1ULL << left_blue_) | (1ULL << left_red_) |
        (1ULL << right_white_) | (1ULL << right_blue_) | (1ULL << right_red_);

    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = pin_mask;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    ApplyOutputsLocked(EyeColor::kOff);

    esp_timer_create_args_t timer_args = {
        .callback = [](void* arg) {
            static_cast<EyesLed*>(arg)->OnBlinkTimer();
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "eyes_led_blink",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &blink_timer_));
}

EyesLed::~EyesLed() {
    std::lock_guard<std::mutex> lock(mutex_);
    StopBlinkTimerLocked();
    if (blink_timer_ != nullptr) {
        esp_timer_delete(blink_timer_);
        blink_timer_ = nullptr;
    }
    ApplyOutputsLocked(EyeColor::kOff);
}

void EyesLed::ApplyOutputsLocked(EyeColor color) {
    const int white = (color == EyeColor::kWhite) ? 1 : 0;
    const int blue  = (color == EyeColor::kBlue)  ? 1 : 0;
    const int red   = (color == EyeColor::kRed)   ? 1 : 0;

    gpio_set_level(left_white_, white);
    gpio_set_level(right_white_, white);
    gpio_set_level(left_blue_, blue);
    gpio_set_level(right_blue_, blue);
    gpio_set_level(left_red_, red);
    gpio_set_level(right_red_, red);
}

void EyesLed::StopBlinkTimerLocked() {
    if (blink_timer_ != nullptr && esp_timer_is_active(blink_timer_)) {
        esp_timer_stop(blink_timer_);
    }
}

void EyesLed::OnBlinkTimer() {
    std::lock_guard<std::mutex> lock(mutex_);
    blink_phase_on_ = !blink_phase_on_;
    ApplyOutputsLocked(blink_phase_on_ ? blink_color_ : EyeColor::kOff);
}

void EyesLed::SetSolid(EyeColor color) {
    std::lock_guard<std::mutex> lock(mutex_);
    StopBlinkTimerLocked();
    blink_color_ = color;
    blink_phase_on_ = (color != EyeColor::kOff);
    ApplyOutputsLocked(color);
}

void EyesLed::StartBlink(EyeColor color, int interval_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    StopBlinkTimerLocked();
    blink_color_ = color;
    blink_phase_on_ = true;
    ApplyOutputsLocked(color);
    if (blink_timer_ != nullptr && interval_ms > 0) {
        esp_timer_start_periodic(blink_timer_, static_cast<uint64_t>(interval_ms) * 1000ULL);
    }
}

void EyesLed::TurnOff() {
    SetSolid(EyeColor::kOff);
}

void EyesLed::OnStateChanged() {
    auto& app = Application::GetInstance();
    auto state = app.GetDeviceState();

    switch (state) {
        case kDeviceStateListening:
            SetSolid(EyeColor::kBlue);
            break;
        case kDeviceStateSpeaking:
        case kDeviceStateNotifying:
            SetSolid(EyeColor::kWhite);
            break;
        case kDeviceStateFatalError:
            SetSolid(EyeColor::kRed);
            break;
        case kDeviceStateStarting:
        case kDeviceStateWifiConfiguring:
        case kDeviceStateConnecting:
        case kDeviceStateActivating:
            StartBlink(EyeColor::kBlue, 500);
            break;
        case kDeviceStateUpgrading:
            StartBlink(EyeColor::kWhite, 200);
            break;
        case kDeviceStateIdle:
        case kDeviceStateAudioTesting:
        case kDeviceStateUnknown:
        default:
            TurnOff();
            break;
    }
}
