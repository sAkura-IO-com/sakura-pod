#include "dm_audio.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/api/pod_audio.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace dm_audio {
namespace {

constexpr const char *TAG = "dm_audio";
constexpr int kSfxCount = 11;
constexpr int kBlock = 512;
constexpr int kChannels = 2;
constexpr int kBgmBuffer = 16 * 1024;
constexpr float kSfxGain = 0.42f;
constexpr float kMusicGain = 0.30f;

struct Voice {
    const uint8_t *pcm = nullptr;
    uint32_t bytes = 0;
    uint32_t pos = 0;
    bool playing = false;
};

struct BgmTrack {
    uint32_t start = 0;
    uint32_t total = 0;
    uint32_t rate = 44100;
    uint32_t bps = 176400;
    char name[17] = {};
};

std::atomic<uint32_t> s_triggers[kSfxCount];
std::atomic<bool> s_running{false};
std::atomic<bool> s_task_done{true};
bool s_started = false;
std::atomic<bool> s_music{true};
std::atomic<int> s_bgm_volume{70};
std::atomic<int> s_sfx_volume{85};
std::atomic<int> s_pending_track{-1};

struct TrackEntry {
    char name[17];
    uint32_t start, total, rate, bps;
};
constexpr int kMaxTracks = 64;
TrackEntry s_tracks[kMaxTracks];
int s_track_count = 0;
int s_current_track = -1;

Voice s_voices[kSfxCount];
uint32_t s_seen[kSfxCount] = {};

pod_audio_stream_t s_stream = 0;
FILE *s_bgm_file = nullptr;
BgmTrack s_track;
uint8_t *s_bgm_buffer = nullptr;
int s_bgm_offset = 0;
int s_bgm_fill = 0;
uint64_t s_bgm_cursor = 0;  // bytes inside the current track

float s_mix[kBlock * kChannels];

struct PackBlob {
    const uint8_t *data;
    uint32_t size;
};

uint32_t le32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}

bool find_blob(const uint8_t *pack, size_t pack_size, const char *name,
               PackBlob &out)
{
    const uint16_t count = uint16_t(pack[6] | (pack[7] << 8));
    const size_t table = 24;
    if (table + size_t(count) * 32 > pack_size) return false;
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t *entry = pack + table + size_t(i) * 32;
        if (std::strncmp(reinterpret_cast<const char *>(entry), name, 16) != 0) {
            continue;
        }
        const uint16_t w = uint16_t(entry[16] | (entry[17] << 8));
        if (w != 0xFFFF) return false;
        const uint32_t offset = le32(entry + 20);
        const uint32_t size = le32(entry + 24);
        if (size_t(offset) + size > pack_size) return false;
        out.data = pack + offset;
        out.size = size;
        return true;
    }
    return false;
}

bool load_bgm_table(const uint8_t *pack, size_t pack_size)
{
    if (pack_size < 24) return false;
    const uint32_t offset = le32(pack + 16);
    if (offset == 0 || size_t(offset) + 4 > pack_size) return false;
    const uint32_t count = le32(pack + offset);
    if (count > uint32_t(kMaxTracks) ||
        size_t(offset) + 4 + size_t(count) * 32 > pack_size) {
        return false;
    }
    s_track_count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *entry = pack + offset + 4 + size_t(i) * 32;
        TrackEntry &t = s_tracks[i];
        memcpy(t.name, entry, 16);
        t.name[16] = 0;
        t.start = le32(entry + 16);
        t.total = le32(entry + 20);
        t.rate = le32(entry + 24);
        t.bps = le32(entry + 28);
    }
    s_track_count = int(count);
    return count > 0;
}

int find_track(const char *name)
{
    for (int i = 0; i < s_track_count; ++i) {
        if (std::strncmp(s_tracks[i].name, name, 16) == 0) return i;
    }
    return -1;
}

void apply_track(int index)
{
    if (index < 0 || index >= s_track_count) return;
    const TrackEntry &t = s_tracks[index];
    s_track.start = t.start;
    s_track.total = t.total;
    s_track.rate = t.rate;
    s_track.bps = t.bps;
    std::snprintf(s_track.name, sizeof(s_track.name), "%s", t.name);
    s_current_track = index;
    if (s_bgm_file != nullptr) {
        std::fseek(s_bgm_file, long(s_track.start), SEEK_SET);
    }
    s_bgm_offset = 0;
    s_bgm_fill = 0;
    s_bgm_cursor = 0;
    ESP_LOGI(TAG, "bgm now %s", s_track.name);
}

void close_bgm()
{
    if (s_bgm_file != nullptr) {
        std::fclose(s_bgm_file);
        s_bgm_file = nullptr;
    }
}

void open_bgm()
{
    close_bgm();
    const char *paths[] = {"/sdcard/th08/thbgm.dat", "/sdcard/thbgm.dat"};
    for (const char *path : paths) {
        s_bgm_file = std::fopen(path, "rb");
        if (s_bgm_file != nullptr) {
            ESP_LOGI(TAG, "bgm source: %s", path);
            break;
        }
    }
    if (s_bgm_file == nullptr) {
        ESP_LOGW(TAG, "thbgm.dat not found, music disabled");
        s_track.total = 0;
        s_current_track = -1;
        return;
    }
    if (s_current_track >= 0) {
        const int idx = s_current_track;
        s_current_track = -1;
        apply_track(idx);
    }
}

void refill_bgm()
{
    if (s_bgm_file == nullptr) return;
    const uint32_t remaining = s_track.total - uint32_t(s_bgm_cursor);
    size_t want = kBgmBuffer;
    if (want > remaining) want = remaining;
    if (want == 0) {
        std::fseek(s_bgm_file, long(s_track.start), SEEK_SET);
        s_bgm_cursor = 0;
        want = kBgmBuffer;
        if (want > s_track.total) want = s_track.total;
    }
    const size_t read =
        std::fread(s_bgm_buffer, 1, want, s_bgm_file);
    if (read < want) {
        std::fseek(s_bgm_file, long(s_track.start), SEEK_SET);
        s_bgm_cursor = 0;
        s_bgm_fill = 0;
        s_bgm_offset = 0;
        return;
    }
    s_bgm_offset = 0;
    s_bgm_fill = int(read);
    s_bgm_cursor += read;
}

void mix_sfx(float *mix, int frames)
{
    for (int i = 0; i < kSfxCount; ++i) {
        Voice &voice = s_voices[i];
        if (!voice.playing) continue;
        const uint32_t total_frames = voice.bytes / 4;
        for (int f = 0; f < frames; ++f) {
            const uint32_t pos = voice.pos / 4;
            if (pos >= total_frames) {
                voice.playing = false;
                break;
            }
            const int16_t *src =
                reinterpret_cast<const int16_t *>(voice.pcm) + pos * 2;
            const float gain = kSfxGain * float(s_sfx_volume.load()) / 100.0f;
            mix[f * 2 + 0] += float(src[0]) * (gain / 32768.0f);
            mix[f * 2 + 1] += float(src[1]) * (gain / 32768.0f);
            voice.pos += 4;
        }
    }
}

void mix_music(float *mix, int frames)
{
    if (s_bgm_file == nullptr || s_track.total == 0 || !s_music.load()) return;
    const bool stereo = s_track.bps >= s_track.rate * 4;
    const int bytes_per_frame = stereo ? 4 : 2;
    for (int f = 0; f < frames; ++f) {
        if (s_bgm_offset + bytes_per_frame > s_bgm_fill) {
            refill_bgm();
            if (s_bgm_fill == 0) break;
        }
        const uint8_t *p = s_bgm_buffer + s_bgm_offset;
        const int16_t left = int16_t(uint16_t(p[0] | (p[1] << 8)));
        const int16_t right =
            stereo ? int16_t(uint16_t(p[2] | (p[3] << 8))) : left;
        const float gain = kMusicGain * float(s_bgm_volume.load()) / 100.0f;
        mix[f * 2 + 0] += float(left) * (gain / 32768.0f);
        mix[f * 2 + 1] += float(right) * (gain / 32768.0f);
        s_bgm_offset += bytes_per_frame;
    }
}

void audio_task(void *arg)
{
    (void)arg;
    while (s_running.load()) {
        const int pending_track = s_pending_track.exchange(-1);
        if (pending_track >= 0) apply_track(pending_track);
        // Pick up newly triggered effects.
        for (int i = 0; i < kSfxCount; ++i) {
            const uint32_t seq = s_triggers[i].load(std::memory_order_relaxed);
            if (seq == s_seen[i]) continue;
            s_seen[i] = seq;
            Voice &voice = s_voices[i];
            if (voice.pcm != nullptr) {
                voice.pos = 0;
                voice.playing = true;
            }
        }

        std::memset(s_mix, 0, sizeof(float) * kBlock * kChannels);
        mix_music(s_mix, kBlock);
        mix_sfx(s_mix, kBlock);
        for (int i = 0; i < kBlock * kChannels; ++i) {
            if (s_mix[i] > 1.0f) s_mix[i] = 1.0f;
            if (s_mix[i] < -1.0f) s_mix[i] = -1.0f;
        }
        size_t written = 0;
        const esp_err_t err = pod_audio_stream_write(s_stream, s_mix, kBlock,
                                                     200, &written);
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    s_running.store(false);
    s_task_done.store(true);
    vTaskDelete(nullptr);
}

}  // namespace

bool start(const uint8_t *pack, size_t pack_size)
{
    if (s_started) return true;
    if (pack == nullptr || pack_size < 32) return false;

    audio_stream_config_t config = {};
    config.sample_rate = 44100;
    config.channels = 2;
    config.usage = AUDIO_USAGE_SYSTEM;
    config.session = 0;
    config.paused = false;
    if (pod_audio_stream_open(&config, &s_stream) != ESP_OK) {
        ESP_LOGW(TAG, "audio stream open failed");
        return false;
    }
    pod_audio_stream_set_gain(s_stream, 32768);

    static const struct {
        const char *name;
        int id;
    } kBlobs[] = {
        {"sfx_shot", 0},        {"sfx_hit", 1},
        {"sfx_enemy_death", 2}, {"sfx_item", 3},
        {"sfx_pdeath", 4},     {"sfx_bomb", 5},
        {"sfx_graze", 6},       {"sfx_spell", 7},
        {"sfx_power", 8},       {"sfx_select", 9},
        {"sfx_ok", 10},
    };
    for (const auto &blob : kBlobs) {
        PackBlob view{};
        if (!find_blob(pack, pack_size, blob.name, view)) {
            ESP_LOGW(TAG, "missing %s", blob.name);
            continue;
        }
        s_voices[blob.id].pcm = view.data;
        s_voices[blob.id].bytes = view.size;
    }

    // Keep the streaming buffer out of internal RAM: I2S DMA descriptors need
    // a contiguous internal block and must win that allocation.
    s_bgm_buffer = static_cast<uint8_t *>(
        heap_caps_malloc(kBgmBuffer, MALLOC_CAP_SPIRAM));
    if (s_bgm_buffer == nullptr) {
        ESP_LOGW(TAG, "no PSRAM for bgm buffer");
    }
    load_bgm_table(pack, pack_size);
    s_current_track = find_track("th08_00.wav");
    open_bgm();

    s_running.store(true);
    s_task_done.store(false);
    if (xTaskCreatePinnedToCore(audio_task, "dm_audio", 8192, nullptr, 5, nullptr,
                                1) != pdPASS) {
        s_running.store(false);
        pod_audio_stream_close(s_stream);
        return false;
    }
    s_started = true;
    ESP_LOGI(TAG, "audio ready (sfx 44.1k stereo)");
    return true;
}

void stop()
{
    if (s_running.load()) {
        s_running.store(false);
        // Let the task leave pod_audio_stream_write before the handle dies.
        for (int i = 0; i < 60 && !s_task_done.load(); ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    close_bgm();
    pod_audio_stream_close(s_stream);
    s_stream = 0;
    if (s_bgm_buffer != nullptr) {
        heap_caps_free(s_bgm_buffer);
        s_bgm_buffer = nullptr;
    }
    s_started = false;
}

void trigger(int effect)
{
    if (effect < 0 || effect >= kSfxCount) return;
    s_triggers[effect].fetch_add(1, std::memory_order_relaxed);
}

void set_music(bool on) { s_music.store(on); }

void set_track(const char *name)
{
    if (name == nullptr) return;
    const int idx = find_track(name);
    if (idx < 0 || idx == s_current_track) return;
    s_pending_track.store(idx);
    ESP_LOGI(TAG, "bgm request %s", name);
}

void set_volumes(int bgm_percent, int sfx_percent)
{
    if (bgm_percent < 0) bgm_percent = 0;
    if (bgm_percent > 100) bgm_percent = 100;
    if (sfx_percent < 0) sfx_percent = 0;
    if (sfx_percent > 100) sfx_percent = 100;
    s_bgm_volume.store(bgm_percent);
    s_sfx_volume.store(sfx_percent);
}

}  // namespace dm_audio
