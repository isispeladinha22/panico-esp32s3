// main/audio/wake_words/micro_wake_word.h
#ifndef MICRO_WAKE_WORD_H
#define MICRO_WAKE_WORD_H

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "audio_codec.h"
#include "wake_word.h"
#include "wake_word_audio_cache.h"

struct FrontendState;

namespace tflite {
class MicroInterpreter;
class MicroResourceVariables;
class MicroAllocator;
}  // namespace tflite

class MicroWakeWord : public WakeWord {
public:
    MicroWakeWord();
    ~MicroWakeWord() override;

    bool Initialize(AudioCodec* codec, srmodel_list_t* models_list) override;
    void Feed(const std::vector<int16_t>& data) override;
    void FeedMono(const int16_t* data, size_t samples);
    void OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) override;
    void Start() override;
    void Stop() override;
    size_t GetFeedSize() override;
    void EncodeWakeWordData() override;
    bool GetWakeWordOpus(std::vector<uint8_t>& opus) override;
    const std::string& GetLastDetectedWakeWord() const override { return last_detected_wake_word_; }
    std::vector<std::string> GetWakeWords() const override;

private:
    static constexpr int kSampleRate = 16000;
    static constexpr int kFeatureStepSamples = 160;   // 10 ms at 16 kHz
    static constexpr int kFeatureSliceSize = 40;      // 40 mel filterbanks
    static constexpr size_t kTensorArenaSize = 96 * 1024;
    static constexpr size_t kVarArenaSize = 32 * 1024;

    void FeedSamples(const int16_t* data, size_t samples, bool mono);
    bool ProcessAudioChunk(const int16_t* samples, size_t count);
    void ResetStreamingState();

    AudioCodec* codec_ = nullptr;
    std::function<void(const std::string& wake_word)> wake_word_detected_callback_;
    std::string wake_word_display_;
    std::string last_detected_wake_word_;

    float probability_cutoff_ = 0.80f;
    size_t sliding_window_size_ = 5;
    int input_frames_per_invoke_ = 3;
    int accumulated_frames_ = 0;

    std::atomic<bool> running_{false};
    std::mutex input_buffer_mutex_;
    std::vector<int16_t> input_buffer_;
    std::deque<float> recent_probabilities_;

    FrontendState* frontend_state_ = nullptr;
    uint8_t* tensor_arena_ = nullptr;
    uint8_t* var_arena_ = nullptr;
    tflite::MicroResourceVariables* resource_variables_ = nullptr;
    tflite::MicroInterpreter* interpreter_ = nullptr;
    void* op_resolver_ = nullptr;

    TaskHandle_t wake_word_encode_task_ = nullptr;
    StaticTask_t* wake_word_encode_task_buffer_ = nullptr;
    StackType_t* wake_word_encode_task_stack_ = nullptr;
    WakeWordAudioCache wake_word_audio_cache_;
    std::deque<std::vector<uint8_t>> wake_word_opus_;
    std::mutex wake_word_mutex_;
    std::condition_variable wake_word_cv_;
};

#endif  // MICRO_WAKE_WORD_H
