// main/audio/wake_words/micro_wake_word.cc
#include "micro_wake_word.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "application.h"
#include "audio_service.h"

#include <frontend.h>
#include <frontend_util.h>
#include "tensorflow/lite/micro/micro_allocator.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_resource_variable.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"

#define TAG "MicroWakeWord"

extern const uint8_t _binary_panico_tflite_start[] asm("_binary_panico_tflite_start");
extern const uint8_t _binary_panico_tflite_end[] asm("_binary_panico_tflite_end");

using MwwOpResolver = tflite::MicroMutableOpResolver<24>;

struct MicroWakeWord::TfliteState {
    std::unique_ptr<MwwOpResolver> resolver;
    tflite::MicroResourceVariables* resource_variables = nullptr;
    std::unique_ptr<tflite::MicroInterpreter> interpreter;
};

MicroWakeWord::MicroWakeWord() : wake_word_opus_() {
#ifdef CONFIG_MICRO_WAKE_WORD_DISPLAY
    wake_word_display_ = CONFIG_MICRO_WAKE_WORD_DISPLAY;
#else
    wake_word_display_ = "Pânico";
#endif
#ifdef CONFIG_MICRO_WAKE_WORD_THRESHOLD
    probability_cutoff_ = CONFIG_MICRO_WAKE_WORD_THRESHOLD / 100.0f;
#endif
#ifdef CONFIG_MICRO_WAKE_WORD_SLIDING_WINDOW
    sliding_window_size_ = CONFIG_MICRO_WAKE_WORD_SLIDING_WINDOW;
#endif
}

MicroWakeWord::~MicroWakeWord() {
    tflite_.reset();

    if (frontend_state_ != nullptr) {
        FrontendFreeStateContents(frontend_state_);
        heap_caps_free(frontend_state_);
        frontend_state_ = nullptr;
    }
    if (tensor_arena_ != nullptr) {
        heap_caps_free(tensor_arena_);
        tensor_arena_ = nullptr;
    }
    if (var_arena_ != nullptr) {
        heap_caps_free(var_arena_);
        var_arena_ = nullptr;
    }
    if (wake_word_encode_task_stack_ != nullptr) {
        heap_caps_free(wake_word_encode_task_stack_);
    }
    if (wake_word_encode_task_buffer_ != nullptr) {
        heap_caps_free(wake_word_encode_task_buffer_);
    }
}

bool MicroWakeWord::Initialize(AudioCodec* codec, srmodel_list_t* /*models_list*/) {
    codec_ = codec;

    const size_t model_size =
        static_cast<size_t>(_binary_panico_tflite_end - _binary_panico_tflite_start);
    ESP_LOGI(TAG, "Loading embedded microWakeWord model (%u bytes), phrase='%s', cutoff=%.2f",
             static_cast<unsigned>(model_size), wake_word_display_.c_str(), probability_cutoff_);

    const tflite::Model* model = tflite::GetModel(_binary_panico_tflite_start);
    if (model == nullptr || model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(TAG, "Invalid TFLite model or schema version mismatch");
        return false;
    }

    // Allocate microfrontend & TFLite arenas in internal SRAM for ~5x faster real-time inference
    frontend_state_ = static_cast<FrontendState*>(
        heap_caps_calloc(1, sizeof(FrontendState), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (frontend_state_ == nullptr) {
        frontend_state_ = static_cast<FrontendState*>(
            heap_caps_calloc(1, sizeof(FrontendState), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (frontend_state_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate FrontendState");
        return false;
    }

    FrontendConfig frontend_cfg = {};
    FrontendFillConfigWithDefaults(&frontend_cfg);
    frontend_cfg.window.size_ms = 30;
    frontend_cfg.window.step_size_ms = 10;
    frontend_cfg.filterbank.num_channels = kFeatureSliceSize;
    frontend_cfg.filterbank.lower_band_limit = 125.0f;
    frontend_cfg.filterbank.upper_band_limit = 7500.0f;
    frontend_cfg.noise_reduction.smoothing_bits = 10;
    frontend_cfg.noise_reduction.even_smoothing = 0.025f;
    frontend_cfg.noise_reduction.odd_smoothing = 0.06f;
    frontend_cfg.noise_reduction.min_signal_remaining = 0.05f;
    frontend_cfg.pcan_gain_control.enable_pcan = 1;
    frontend_cfg.pcan_gain_control.strength = 0.95f;
    frontend_cfg.pcan_gain_control.offset = 80.0f;
    frontend_cfg.pcan_gain_control.gain_bits = 21;
    frontend_cfg.log_scale.enable_log = 1;
    frontend_cfg.log_scale.scale_shift = 6;

    if (!FrontendPopulateState(&frontend_cfg, frontend_state_, kSampleRate)) {
        ESP_LOGE(TAG, "Failed to initialize microfrontend state");
        return false;
    }

    tensor_arena_ = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, kTensorArenaSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (tensor_arena_ == nullptr) {
        tensor_arena_ = static_cast<uint8_t*>(
            heap_caps_aligned_alloc(16, kTensorArenaSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    var_arena_ = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, kVarArenaSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (var_arena_ == nullptr) {
        var_arena_ = static_cast<uint8_t*>(
            heap_caps_aligned_alloc(16, kVarArenaSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (tensor_arena_ == nullptr || var_arena_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate TFLite arenas");
        return false;
    }

    tflite_ = std::make_unique<TfliteState>();
    tflite_->resolver = std::make_unique<MwwOpResolver>();
    auto* resolver = tflite_->resolver.get();
    resolver->AddCallOnce();
    resolver->AddVarHandle();
    resolver->AddReadVariable();
    resolver->AddAssignVariable();
    resolver->AddConv2D();
    resolver->AddDepthwiseConv2D();
    resolver->AddFullyConnected();
    resolver->AddStridedSlice();
    resolver->AddConcatenation();
    resolver->AddSplit();
    resolver->AddSplitV();
    resolver->AddReshape();
    resolver->AddExpandDims();
    resolver->AddLogistic();
    resolver->AddQuantize();
    resolver->AddDequantize();
    resolver->AddAdd();
    resolver->AddMul();
    resolver->AddMean();
    resolver->AddPad();
    resolver->AddTranspose();
    resolver->AddShape();
    resolver->AddPack();
    resolver->AddSlice();

    auto* var_allocator = tflite::MicroAllocator::Create(var_arena_, kVarArenaSize);
    if (var_allocator == nullptr) {
        ESP_LOGE(TAG, "Failed to create variable allocator");
        return false;
    }
    tflite_->resource_variables = tflite::MicroResourceVariables::Create(var_allocator, 32);
    if (tflite_->resource_variables == nullptr) {
        ESP_LOGE(TAG, "Failed to create MicroResourceVariables");
        return false;
    }

    tflite_->interpreter = std::make_unique<tflite::MicroInterpreter>(
        model, *resolver, tensor_arena_, kTensorArenaSize, tflite_->resource_variables);
    if (tflite_->interpreter->AllocateTensors() != kTfLiteOk) {
        ESP_LOGE(TAG, "AllocateTensors failed (arena=%u bytes)",
                 static_cast<unsigned>(kTensorArenaSize));
        return false;
    }

    TfLiteTensor* input = tflite_->interpreter->input(0);
    if (input == nullptr || input->dims == nullptr || input->dims->size < 3) {
        ESP_LOGE(TAG, "Unexpected model input tensor shape");
        return false;
    }
    input_frames_per_invoke_ = input->dims->data[1];
    const int input_bins = input->dims->data[2];
    ESP_LOGI(TAG, "microWakeWord ready: input=[1, %d, %d] type=%d arena_used=%u bytes",
             input_frames_per_invoke_, input_bins, input->type,
             static_cast<unsigned>(tflite_->interpreter->arena_used_bytes()));

    input_buffer_.reserve(kFeatureStepSamples * 4);

#if CONFIG_SEND_WAKE_WORD_DATA
    if (!wake_word_audio_cache_.Initialize(kSampleRate * 2)) {
        ESP_LOGW(TAG, "Wake-word audio upload disabled: PSRAM cache allocation failed");
    }
#endif
    return true;
}

void MicroWakeWord::ResetStreamingState() {
    accumulated_frames_ = 0;
    recent_probabilities_.clear();
    // Do NOT call FrontendReset(frontend_state_) here: resetting microfrontend
    // wipes the PCAN/noise-reduction room noise floor and causes missed wakes
    // for several seconds after returning to standby.
    if (tflite_ && tflite_->interpreter) {
        tflite_->interpreter->Reset();
    }
}

void MicroWakeWord::OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) {
    wake_word_detected_callback_ = std::move(callback);
}

std::vector<std::string> MicroWakeWord::GetWakeWords() const {
    if (!tflite_ || !tflite_->interpreter || wake_word_display_.empty()) {
        return {};
    }
    return {wake_word_display_};
}

void MicroWakeWord::Start() {
    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    ResetStreamingState();
    input_buffer_.clear();
    // Ignore residual audio in the AFE ring buffer for 1.5s when entering speaking state
    const bool is_speaking =
        Application::GetInstance().GetDeviceState() == kDeviceStateSpeaking;
    ignore_until_us_ = is_speaking ? (esp_timer_get_time() + 1500000LL) : 0;
    running_ = true;
}

void MicroWakeWord::Stop() {
    running_ = false;
    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    input_buffer_.clear();
    ResetStreamingState();
}

size_t MicroWakeWord::GetFeedSize() {
    return kFeatureStepSamples;
}

void MicroWakeWord::Feed(const std::vector<int16_t>& data) {
    FeedSamples(data.data(), data.size(), false);
}

void MicroWakeWord::FeedMono(const int16_t* data, size_t samples) {
    FeedSamples(data, samples, true);
}

void MicroWakeWord::FeedSamples(const int16_t* data, size_t samples, bool mono) {
    if (!tflite_ || !tflite_->interpreter || data == nullptr || samples == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(input_buffer_mutex_);
    if (!running_) {
        return;
    }

    if (!mono && codec_ != nullptr && codec_->input_channels() > 1) {
        const size_t ch = codec_->input_channels();
        for (size_t i = 0; i < samples; i += ch) {
            input_buffer_.push_back(data[i]);
        }
    } else {
        input_buffer_.insert(input_buffer_.end(), data, data + samples);
    }

    while (input_buffer_.size() >= static_cast<size_t>(kFeatureStepSamples) && running_) {
        size_t consumed = 0;
        const bool detected = ProcessAudioChunk(input_buffer_.data(), input_buffer_.size(), consumed);
        if (consumed == 0) {
            break;
        }
#if CONFIG_SEND_WAKE_WORD_DATA
        wake_word_audio_cache_.Store(input_buffer_.data(), consumed);
#endif
        if (detected) {
            last_detected_wake_word_ = wake_word_display_;
            running_ = false;
            input_buffer_.clear();
            ResetStreamingState();
            if (wake_word_detected_callback_) {
                wake_word_detected_callback_(last_detected_wake_word_);
            }
            break;
        }
        input_buffer_.erase(input_buffer_.begin(), input_buffer_.begin() + consumed);
    }
}

bool MicroWakeWord::ProcessAudioChunk(const int16_t* samples, size_t count, size_t& samples_consumed) {
    samples_consumed = 0;
    FrontendOutput output = FrontendProcessSamples(frontend_state_, samples, count, &samples_consumed);
    if (output.size != static_cast<size_t>(kFeatureSliceSize)) {
        return false;
    }

    TfLiteTensor* input = tflite_->interpreter->input(0);
    const float in_scale = input->params.scale;
    const int32_t in_zero = input->params.zero_point;
    const size_t offset = static_cast<size_t>(accumulated_frames_) * kFeatureSliceSize;

    // Exact ESPHome micro_wake_word integer quantization: ((val * 256) + 333) / 666 - 128
    if (input->type == kTfLiteInt8) {
        constexpr int32_t kValueScale = 256;
        constexpr int32_t kValueDiv = 666;
        int8_t* dst = input->data.int8 + offset;
        for (int i = 0; i < kFeatureSliceSize; ++i) {
            int32_t q = ((static_cast<int32_t>(output.values[i]) * kValueScale) + (kValueDiv / 2)) / kValueDiv;
            q += -128;
            dst[i] = static_cast<int8_t>(std::clamp<int32_t>(q, -128, 127));
        }
    } else if (input->type == kTfLiteUInt8) {
        constexpr float kFrontendScale = 0.0390625f;
        uint8_t* dst = input->data.uint8 + offset;
        for (int i = 0; i < kFeatureSliceSize; ++i) {
            const float fval = static_cast<float>(output.values[i]) * kFrontendScale;
            const int32_t q = static_cast<int32_t>(std::lroundf(fval / in_scale)) + in_zero;
            dst[i] = static_cast<uint8_t>(std::clamp<int32_t>(q, 0, 255));
        }
    } else {
        constexpr float kFrontendScale = 0.0390625f;
        float* dst = input->data.f + offset;
        for (int i = 0; i < kFeatureSliceSize; ++i) {
            dst[i] = static_cast<float>(output.values[i]) * kFrontendScale;
        }
    }

    accumulated_frames_++;
    if (accumulated_frames_ < input_frames_per_invoke_) {
        return false;
    }
    accumulated_frames_ = 0;

    if (tflite_->interpreter->Invoke() != kTfLiteOk) {
        ESP_LOGE(TAG, "TFLite Invoke failed");
        return false;
    }

    TfLiteTensor* out = tflite_->interpreter->output(0);
    float prob = 0.0f;
    if (out->type == kTfLiteUInt8) {
        prob = (static_cast<float>(out->data.uint8[0]) - out->params.zero_point) * out->params.scale;
    } else if (out->type == kTfLiteInt8) {
        prob = (static_cast<float>(out->data.int8[0]) - out->params.zero_point) * out->params.scale;
    } else {
        prob = out->data.f[0];
    }

    if (esp_timer_get_time() < ignore_until_us_) {
        recent_probabilities_.clear();
        return false;
    }

    recent_probabilities_.push_back(prob);
    while (recent_probabilities_.size() > sliding_window_size_) {
        recent_probabilities_.pop_front();
    }

    if (recent_probabilities_.size() < sliding_window_size_) {
        return false;
    }

    float sum = 0.0f;
    for (float p : recent_probabilities_) {
        sum += p;
    }
    const float avg_prob = sum / static_cast<float>(recent_probabilities_.size());
    const bool is_speaking =
        Application::GetInstance().GetDeviceState() == kDeviceStateSpeaking;
    const float active_cutoff = is_speaking ? speaking_probability_cutoff_ : probability_cutoff_;
    const int64_t now_us = esp_timer_get_time();
    const bool log_high_prob = (prob >= 0.35f) && ((now_us - last_debug_log_us_) >= 800000LL);
    const bool log_speaking_diag = is_speaking && ((now_us - last_debug_log_us_) >= 1500000LL);
    if (log_high_prob || log_speaking_diag) {
        int32_t peak = 0;
        for (size_t i = 0; i < count; ++i) {
            int32_t v = static_cast<int32_t>(samples[i]);
            int32_t a = v < 0 ? -v : v;
            if (a > peak) {
                peak = a;
            }
        }
        last_debug_log_us_ = now_us;
        ESP_LOGI(TAG, "prob=%.3f avg=%.3f peak=%ld (cutoff=%.2f speaking=%d)",
                 prob, avg_prob, static_cast<long>(peak), active_cutoff, is_speaking ? 1 : 0);
    }
    if (avg_prob >= active_cutoff) {
        ESP_LOGI(TAG, "Wake word '%s' detected! avg_prob=%.3f (cutoff=%.2f, speaking=%d)",
                 wake_word_display_.c_str(), avg_prob, active_cutoff, is_speaking ? 1 : 0);
        return true;
    }
    return false;
}

void MicroWakeWord::EncodeWakeWordData() {
    const size_t stack_size = 4096 * 7;
    wake_word_opus_.clear();
    if (wake_word_encode_task_stack_ == nullptr) {
        wake_word_encode_task_stack_ =
            static_cast<StackType_t*>(heap_caps_malloc(stack_size, MALLOC_CAP_SPIRAM));
        assert(wake_word_encode_task_stack_ != nullptr);
    }
    if (wake_word_encode_task_buffer_ == nullptr) {
        wake_word_encode_task_buffer_ =
            static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL));
        assert(wake_word_encode_task_buffer_ != nullptr);
    }

    wake_word_encode_task_ = xTaskCreateStatic(
        [](void* arg) {
            auto* self = static_cast<MicroWakeWord*>(arg);
            auto start_time = esp_timer_get_time();
            esp_opus_enc_config_t opus_enc_cfg = AS_OPUS_ENC_CONFIG();
            void* encoder_handle = nullptr;
            auto ret = esp_opus_enc_open(&opus_enc_cfg, sizeof(esp_opus_enc_config_t), &encoder_handle);
            if (encoder_handle == nullptr) {
                ESP_LOGE(TAG, "Failed to create wake-word Opus encoder: %d", ret);
                self->wake_word_audio_cache_.Clear();
                {
                    std::lock_guard<std::mutex> lock(self->wake_word_mutex_);
                    self->wake_word_opus_.emplace_back();
                    self->wake_word_cv_.notify_all();
                }
                vTaskDelete(nullptr);
                return;
            }

            int frame_size = 0;
            int outbuf_size = 0;
            esp_opus_enc_get_frame_size(encoder_handle, &frame_size, &outbuf_size);
            frame_size /= sizeof(int16_t);
            int packets = 0;
            std::vector<int16_t> in_buffer(frame_size);
            esp_audio_enc_in_frame_t in = {};
            esp_audio_enc_out_frame_t out = {};
            const size_t cached_samples = self->wake_word_audio_cache_.Size();

            for (size_t offset = 0; offset + static_cast<size_t>(frame_size) <= cached_samples;
                 offset += frame_size) {
                if (self->wake_word_audio_cache_.Read(offset, in_buffer.data(), frame_size) !=
                    static_cast<size_t>(frame_size)) {
                    break;
                }
                std::vector<uint8_t> opus_buf(outbuf_size);
                in.buffer = reinterpret_cast<uint8_t*>(in_buffer.data());
                in.len = frame_size * sizeof(int16_t);
                out.buffer = opus_buf.data();
                out.len = outbuf_size;
                out.encoded_bytes = 0;
                ret = esp_opus_enc_process(encoder_handle, &in, &out);
                if (ret == ESP_AUDIO_ERR_OK) {
                    std::lock_guard<std::mutex> lock(self->wake_word_mutex_);
                    self->wake_word_opus_.emplace_back(opus_buf.data(),
                                                       opus_buf.data() + out.encoded_bytes);
                    self->wake_word_cv_.notify_all();
                    ++packets;
                }
            }
            self->wake_word_audio_cache_.Clear();
            esp_opus_enc_close(encoder_handle);
            ESP_LOGI(TAG, "Encoded microWakeWord into %d opus packets in %ld ms", packets,
                     static_cast<long>((esp_timer_get_time() - start_time) / 1000));
            {
                std::lock_guard<std::mutex> lock(self->wake_word_mutex_);
                self->wake_word_opus_.emplace_back();
                self->wake_word_cv_.notify_all();
            }
            vTaskDelete(nullptr);
        },
        "encode_mww", stack_size, this, 2, wake_word_encode_task_stack_,
        wake_word_encode_task_buffer_);
}

bool MicroWakeWord::GetWakeWordOpus(std::vector<uint8_t>& opus) {
    std::unique_lock<std::mutex> lock(wake_word_mutex_);
    wake_word_cv_.wait(lock, [this]() { return !wake_word_opus_.empty(); });
    opus.swap(wake_word_opus_.front());
    wake_word_opus_.pop_front();
    return !opus.empty();
}
