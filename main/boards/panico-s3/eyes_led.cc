// main/boards/panico-s3/eyes_led.cc
#include "eyes_led.h"
#include "application.h"

#include <cctype>
#include <cstring>
#include <string>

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

    ApplyPairLocked(EyeColor::kOff, EyeColor::kOff);

    esp_timer_create_args_t timer_args = {
        .callback = [](void* arg) {
            static_cast<EyesLed*>(arg)->OnAnimTimer();
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "eyes_led_anim",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &anim_timer_));
}

EyesLed::~EyesLed() {
    std::lock_guard<std::mutex> lock(mutex_);
    StopAnimTimerLocked();
    if (anim_timer_ != nullptr) {
        esp_timer_delete(anim_timer_);
        anim_timer_ = nullptr;
    }
    ApplyPairLocked(EyeColor::kOff, EyeColor::kOff);
}

void EyesLed::ApplyPairLocked(EyeColor left, EyeColor right) {
    gpio_set_level(left_white_, left == EyeColor::kWhite ? 1 : 0);
    gpio_set_level(left_blue_,  left == EyeColor::kBlue  ? 1 : 0);
    gpio_set_level(left_red_,   left == EyeColor::kRed   ? 1 : 0);

    gpio_set_level(right_white_, right == EyeColor::kWhite ? 1 : 0);
    gpio_set_level(right_blue_,  right == EyeColor::kBlue  ? 1 : 0);
    gpio_set_level(right_red_,   right == EyeColor::kRed   ? 1 : 0);
}

void EyesLed::StopAnimTimerLocked() {
    if (anim_timer_ != nullptr && esp_timer_is_active(anim_timer_)) {
        esp_timer_stop(anim_timer_);
    }
}

void EyesLed::OnAnimTimer() {
    std::lock_guard<std::mutex> lock(mutex_);
    switch (anim_mode_) {
        case EyeAnimMode::kBlinkBoth:
            anim_phase_ = !anim_phase_;
            ApplyPairLocked(anim_phase_ ? anim_color_ : EyeColor::kOff,
                            anim_phase_ ? anim_color_ : EyeColor::kOff);
            break;
        case EyeAnimMode::kAlternateBlueRed:
            anim_phase_ = !anim_phase_;
            if (anim_phase_) {
                ApplyPairLocked(EyeColor::kBlue, EyeColor::kRed);
            } else {
                ApplyPairLocked(EyeColor::kRed, EyeColor::kBlue);
            }
            break;
        case EyeAnimMode::kWinkRight:
            // Finish wink: restore both eyes to base color
            anim_mode_ = EyeAnimMode::kNone;
            ApplyPairLocked(anim_color_, anim_color_);
            break;
        case EyeAnimMode::kNone:
        default:
            break;
    }
}

void EyesLed::SetSolid(EyeColor color) {
    std::lock_guard<std::mutex> lock(mutex_);
    StopAnimTimerLocked();
    anim_mode_ = EyeAnimMode::kNone;
    anim_color_ = color;
    anim_phase_ = (color != EyeColor::kOff);
    ApplyPairLocked(color, color);
}

void EyesLed::StartBlink(EyeColor color, int interval_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    StopAnimTimerLocked();
    anim_mode_ = EyeAnimMode::kBlinkBoth;
    anim_color_ = color;
    anim_phase_ = true;
    ApplyPairLocked(color, color);
    if (anim_timer_ != nullptr && interval_ms > 0) {
        esp_timer_start_periodic(anim_timer_, static_cast<uint64_t>(interval_ms) * 1000ULL);
    }
}

void EyesLed::StartAlternateBlueRed(int interval_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    StopAnimTimerLocked();
    anim_mode_ = EyeAnimMode::kAlternateBlueRed;
    anim_color_ = EyeColor::kWhite;
    anim_phase_ = true;
    ApplyPairLocked(EyeColor::kBlue, EyeColor::kRed);
    if (anim_timer_ != nullptr && interval_ms > 0) {
        esp_timer_start_periodic(anim_timer_, static_cast<uint64_t>(interval_ms) * 1000ULL);
    }
}

void EyesLed::TriggerWink(EyeColor base_color, int duration_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    StopAnimTimerLocked();
    anim_mode_ = EyeAnimMode::kWinkRight;
    anim_color_ = base_color;
    anim_phase_ = true;
    ApplyPairLocked(base_color, EyeColor::kOff);
    if (anim_timer_ != nullptr && duration_ms > 0) {
        esp_timer_start_once(anim_timer_, static_cast<uint64_t>(duration_ms) * 1000ULL);
    }
}

void EyesLed::TurnOff() {
    SetSolid(EyeColor::kOff);
}

bool EyesLed::ContainsSwearWord(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    std::string lower;
    lower.reserve(std::strlen(text) + 2);
    lower.push_back(' ');
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p != '\0'; ++p) {
        lower.push_back(static_cast<char>(std::tolower(*p)));
    }
    lower.push_back(' ');

    static constexpr const char* kSwearPatterns[] = {
        "porra", "caralho", "merda", "puto", "puta", "cacete",
        "fuder", "foder", "foda", "bosta", "bunda", " cu ", " cu,", " cu.", " cu!", " cu?",
        "arrombad", "desgrac", "desgra\xc3\xa7", "pqp", "vsf",
    };
    for (const char* pat : kSwearPatterns) {
        if (lower.find(pat) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void EyesLed::OnEmotion(const char* emotion) {
    if (emotion == nullptr) {
        return;
    }
    auto state = Application::GetInstance().GetDeviceState();
    if (state != kDeviceStateSpeaking && state != kDeviceStateNotifying) {
        return;
    }

    if (std::strcmp(emotion, "angry") == 0 ||
        std::strcmp(emotion, "shocked") == 0 ||
        std::strcmp(emotion, "embarrassed") == 0 ||
        std::strcmp(emotion, "surprised") == 0 ||
        std::strcmp(emotion, "sad") == 0) {
        SetSolid(EyeColor::kRed);
    } else if (std::strcmp(emotion, "confused") == 0 ||
               std::strcmp(emotion, "silly") == 0) {
        StartAlternateBlueRed(350);
    } else if (std::strcmp(emotion, "winking") == 0) {
        TriggerWink(EyeColor::kWhite, 280);
    } else {
        SetSolid(EyeColor::kWhite);
    }
}

void EyesLed::OnAssistantMessage(const char* text) {
    auto state = Application::GetInstance().GetDeviceState();
    if (state != kDeviceStateSpeaking && state != kDeviceStateNotifying) {
        return;
    }
    if (ContainsSwearWord(text)) {
        SetSolid(EyeColor::kRed);
    }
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
