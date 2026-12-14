#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include "esp_log.h"

#include "esp_host.hpp"
#include "../upstream/web/cpp/game/WaveAudio.hpp"
#include "../upstream/web/cpp/platform/PlatformDevices.hpp"

namespace th08 {
namespace {
constexpr const char* TAG = "th08_audio";

struct Voice {
    WaveFormat format{};
    std::vector<u8> pcm;
    bool playing = false;
    bool loop = false;
    u32 cursor = 0;
    i32 volume = 0;
    i32 pan = 0;
};

class EspSound final : public SoundDevice {
public:
    i32 create_pcm(u32 handle, const WaveFormat& format, const u8* data,
                   u32 size) override {
        if (data == nullptr || size == 0 || size % format.align != 0) {
            return -1;
        }
        auto voice = std::make_unique<Voice>();
        voice->format = format;
        // Sound effects are tiny on disk but there are 46 of them. Keeping all
        // decoded PCM resident costs several megabytes; the mixer milestone
        // will stream them on demand. For now retain the format and length so
        // the supervisor's prepare/play path stays exact.
        voice->cursor = size;
        voices_[handle] = std::move(voice);
        return 0;
    }

    i32 music_format(u32 handle, const BgmFormat& format, bool loop) override {
        auto voice = std::make_unique<Voice>();
        voice->format = format.format;
        voice->loop = loop;
        voice->playing = false;
        // BGM is streamed from thbgm.dat in the next milestone. Keep the
        // handle and format alive so the supervisor's audio state machine is
        // exercised exactly like the portable build.
        music_ = std::move(voice);
        music_format_ = format;
        music_handle_ = handle;
        music_loop_ = loop;
        ESP_LOGI(TAG, "music %s start=%d total=%d", format.name,
                 int(format.start), int(format.total));
        return 0;
    }

    i32 stop(u32 handle) override {
        if (handle == music_handle_ && music_) {
            music_->playing = false;
            return 0;
        }
        if (auto* voice = get(handle)) {
            voice->playing = false;
            return 0;
        }
        return -1;
    }

    i32 position(u32 handle, u32 cursor) override {
        if (auto* voice = get(handle)) {
            voice->cursor = cursor;
            return 0;
        }
        if (handle == music_handle_ && music_) {
            music_->cursor = cursor;
            return 0;
        }
        return -1;
    }

    i32 pan(u32 handle, i32 value) override {
        if (auto* voice = get(handle)) {
            voice->pan = value;
            return 0;
        }
        return -1;
    }

    i32 volume(u32 handle, i32 value) override {
        if (auto* voice = get(handle)) {
            voice->volume = value;
            return 0;
        }
        if (handle == music_handle_ && music_) {
            music_->volume = value;
            return 0;
        }
        return -1;
    }

    i32 play(u32 handle, u32, u32 flags) override {
        if (handle == music_handle_ && music_) {
            music_->playing = true;
            music_->loop = (flags & 1) != 0 || music_loop_;
            return 0;
        }
        if (auto* voice = get(handle)) {
            voice->playing = true;
            voice->loop = (flags & 1) != 0;
            voice->cursor = 0;
            return 0;
        }
        return -1;
    }

    void release(u32 handle) override {
        voices_.erase(handle);
        if (handle == music_handle_) {
            music_.reset();
        }
    }

    void midi_open() override {}
    void midi_close(u32) override {}
    void midi_message(const u8*, u32, u32) override {}

    void stop_all() {
        for (auto& entry : voices_) {
            entry.second->playing = false;
        }
        if (music_) {
            music_->playing = false;
        }
    }

private:
    Voice* get(u32 handle) {
        auto found = voices_.find(handle);
        return found == voices_.end() ? nullptr : found->second.get();
    }

    std::map<u32, std::unique_ptr<Voice>> voices_;
    std::unique_ptr<Voice> music_;
    BgmFormat music_format_{};
    u32 music_handle_ = 0;
    bool music_loop_ = false;
};

EspSound g_sound;
}  // namespace

SoundDevice& sound_device() { return g_sound; }

}  // namespace th08

namespace th08 {
FileDevice& file_device() { return esp_file_device(); }
}
