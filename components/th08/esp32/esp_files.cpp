#include "esp_host.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <strings.h>
#include <memory>
#include <string>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "../upstream/web/cpp/platform/BrowserRuntime.hpp"
#include "../upstream/web/cpp/platform/ResourceManager.hpp"
#include "../upstream/web/cpp/platform/PlatformDevices.hpp"

extern "C" {
unsigned char* th08_stbi_load_from_memory(const unsigned char* buffer, int len,
                                          int* x, int* y,
                                          int* channels_in_file,
                                          int desired_channels);
void th08_stbi_image_free(void* retval_from_stbi_load);
const char* th08_stbi_failure_reason(void);
bool th08_png_decode_rgb565_into(const uint8_t* data, uint32_t length,
                                 uint32_t* width, uint32_t* height,
                                 std::vector<uint8_t>* out);
}

extern "C" {
extern const unsigned char cp932_bin_start[] asm("_binary_cp932_bin_start");
extern const unsigned char cp932_bin_end[] asm("_binary_cp932_bin_end");
extern const unsigned char blend_bin_start[] asm("_binary_blend_bin_start");
extern const unsigned char blend_bin_end[] asm("_binary_blend_bin_end");
}

namespace th08 {
namespace {
constexpr const char* TAG = "th08_files";
constexpr const char* kRoot = "/sdcard/th08";
constexpr const char* kSave = "/sdcard/th08/save";

bool exists(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0;
}

bool is_regular(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

void mkdir_p(const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return;
    }
    std::string current;
    for (const char* p = path; *p != '\0'; ++p) {
        current.push_back(*p);
        if (*p == '/' && current.size() > 1) {
            mkdir(current.c_str(), 0775);
        }
    }
    mkdir(current.c_str(), 0775);
}

std::string data_root() {
    if (is_regular("/sdcard/th08/th08.dat") ||
        is_regular("/sdcard/th08/thbgm.dat")) {
        return "/sdcard/th08";
    }
    return "/sdcard";
}

std::string font_root() {
    if (exists("/sdcard/th08/fonts")) {
        return "/sdcard/th08/fonts";
    }
    if (exists("/sdcard/fonts")) {
        return "/sdcard/fonts";
    }
    return "/sdcard/th08/fonts";
}

std::string resolve_virtual(const char* name) {
    if (name == nullptr || *name == '\0') {
        return {};
    }
    std::string path(name);
    for (char& c : path) {
        if (c == '\\') {
            c = '/';
        }
    }
    if (path.rfind("/sdcard/", 0) == 0) {
        return path;
    }
    if (path.rfind("/fonts/", 0) == 0) {
        const auto base = path.substr(7);
        const auto preferred = font_root() + "/" + base;
        if (is_regular(preferred)) {
            return preferred;
        }
        for (const auto& root : {std::string(kRoot) + "/fonts",
                                 std::string("/sdcard/fonts"),
                                 std::string(kRoot)}) {
            const auto candidate = root + "/" + base;
            if (is_regular(candidate)) {
                return candidate;
            }
        }
        return preferred;
    }
    if (path.rfind("/thcrap/", 0) == 0) {
        const auto root = data_root();
        const auto candidate = root + path;
        if (is_regular(candidate)) {
            return candidate;
        }
        return std::string(kRoot) + path;
    }
    if (path[0] == '/') {
        path.erase(0, 1);
    }
    const auto root = data_root();
    const auto preferred = root + "/" + path;
    if (is_regular(preferred)) {
        return preferred;
    }
    const auto fallback = std::string(kRoot) + "/" + path;
    if (is_regular(fallback)) {
        return fallback;
    }
    return preferred;
}

bool allowed_save(const std::string& name) {
    if (name == "score.dat" || name == "th08.cfg" || name == "score.txt") {
        return true;
    }
    if (name.rfind("replay/", 0) != 0 || name.size() < 16 ||
        name.size() > 24 || name.substr(name.size() - 4) != ".rpy") {
        return false;
    }
    const auto id = name.substr(7, name.size() - 11);
    if (id.size() != 2 && (id.size() != 6 || id.substr(0, 2) != "ud")) {
        return false;
    }
    for (char c : id) {
        if (!std::isalnum(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

class SdArchiveSource final : public ArchiveSource {
public:
    explicit SdArchiveSource(const std::string& path) : path_(path) {
        file_ = std::fopen(path.c_str(), "rb");
        if (file_ != nullptr) {
            std::fseek(file_, 0, SEEK_END);
            const long end = std::ftell(file_);
            std::fseek(file_, 0, SEEK_SET);
            size_ = end > 0 ? u32(end) : 0;
        }
    }
    ~SdArchiveSource() override {
        if (file_ != nullptr) {
            std::fclose(file_);
        }
    }
    u32 size() const override { return size_; }
    bool read(u32 offset, u8* output, u32 count) override {
        if (file_ == nullptr || output == nullptr) {
            return false;
        }
        if (std::fseek(file_, long(offset), SEEK_SET) != 0) {
            return false;
        }
        return std::fread(output, 1, count, file_) == count;
    }
    const std::string& path() const { return path_; }

private:
    std::string path_;
    FILE* file_ = nullptr;
    u32 size_ = 0;
};

struct SdFiles final : FileDevice {
    bool save(const char* path, const u8* bytes, u32 size) override {
        if (path == nullptr || (bytes == nullptr && size != 0)) {
            return false;
        }
        std::string name(path);
        for (char& c : name) {
            if (c == '\\') {
                c = '/';
            }
        }
        while (name.rfind("./", 0) == 0) {
            name.erase(0, 2);
        }
        if (!allowed_save(name)) {
            ESP_LOGW(TAG, "拒绝写入存档路径: %s", name.c_str());
            return false;
        }
        const auto target = std::string(kSave) + "/" + name;
        const auto slash = target.rfind('/');
        if (slash != std::string::npos) {
            mkdir_p(target.substr(0, slash).c_str());
        }
        FILE* file = std::fopen(target.c_str(), "wb");
        if (file == nullptr) {
            ESP_LOGE(TAG, "无法写入 %s", target.c_str());
            return false;
        }
        const bool ok = size == 0 || std::fwrite(bytes, 1, size, file) == size;
        std::fclose(file);
        if (!ok) {
            ESP_LOGE(TAG, "写入不完整 %s", target.c_str());
        }
        return ok;
    }

    void calendar(char* date, char* stamp) override {
        const std::time_t now = std::time(nullptr);
        struct tm local {};
        localtime_r(&now, &local);
        if (date != nullptr) {
            std::strftime(date, 6, "%m/%d", &local);
        }
        if (stamp != nullptr) {
            std::strftime(stamp, 20, "%y/%m/%d %H:%M:%S", &local);
        }
    }

    u32 milliseconds() override {
        return u32(esp_timer_get_time() / 1000);
    }

    u16 supplemental_input() override { return 0; }

    void replay_error() override {
        ESP_LOGW(TAG, "无法读取 replay 文件");
    }
};

}  // namespace

bool esp_th08_prepare_storage() {
    mkdir_p(kRoot);
    mkdir_p(kSave);
    mkdir_p("/sdcard/th08/save/replay");
    mkdir_p("/sdcard/th08/cache");
    mkdir_p("/sdcard/th08/fonts");
    const auto root = data_root();
    if (!is_regular(root + "/th08.dat")) {
        ESP_LOGE(TAG, "找不到 th08.dat（查找 /sdcard/th08/ 或 /sdcard/）");
        return false;
    }
    ESP_LOGI(TAG, "数据根目录: %s", root.c_str());
    return true;
}

std::string esp_th08_data_path(const char* name) {
    return resolve_virtual(name);
}

std::string esp_th08_save_path(const char* name) {
    return std::string(kSave) + "/" + (name != nullptr ? name : "");
}

bool sdl_read_file(const char* path, std::vector<u8>& result) {
    result.clear();
    const auto resolved = resolve_virtual(path);
    FILE* file = std::fopen(resolved.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fseek(file, 0, SEEK_END);
    const long end = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (end < 0) {
        std::fclose(file);
        return false;
    }
    result.resize(std::size_t(end));
    const bool ok = result.empty() ||
                    std::fread(result.data(), 1, result.size(), file) == result.size();
    std::fclose(file);
    return ok;
}

bool sdl_decode_image(BrowserRuntime& runtime, const char* name,
                      const std::vector<u8>& bytes) {
    const char* dot = name != nullptr ? std::strrchr(name, '.') : nullptr;
    if (dot != nullptr && (strcasecmp(dot, ".jpg") == 0 ||
                           strcasecmp(dot, ".jpeg") == 0)) {
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> pixels;
        if (th08_jpeg_decode_rgb565_into(bytes.data(), u32(bytes.size()), &w, &h,
                                         &pixels)) {
            if (runtime.put_image_rgb565_owned(name, w, h, std::move(pixels))) {
                return true;
            }
        }
        ESP_LOGW(TAG, "硬件 JPEG 失败，尝试 stb: %s", name != nullptr ? name : "?");
    }
    if (dot != nullptr && strcasecmp(dot, ".png") == 0) {
        ESP_LOGI(TAG, "png probe %02x %02x %02x %02x %02x %02x %02x %02x",
                 bytes.size()>0?bytes[0]:0, bytes.size()>1?bytes[1]:0,
                 bytes.size()>2?bytes[2]:0, bytes.size()>3?bytes[3]:0,
                 bytes.size()>4?bytes[4]:0, bytes.size()>5?bytes[5]:0,
                 bytes.size()>6?bytes[6]:0, bytes.size()>7?bytes[7]:0);
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> pixels;
        if (th08_png_decode_rgb565_into(bytes.data(), u32(bytes.size()), &w, &h,
                                        &pixels)) {
            if (runtime.put_image_rgb565_owned(name, w, h, std::move(pixels))) {
                return true;
            }
        }
        ESP_LOGW(TAG, "流式 PNG 解码失败，尝试 stb: %s", name != nullptr ? name : "?");
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    ESP_LOGI(TAG, "decode image %s bytes=%u", name != nullptr ? name : "?",
             unsigned(bytes.size()));
    auto* rgba = th08_stbi_load_from_memory(bytes.data(), int(bytes.size()), &width,
                                       &height, &channels, 4);
    if (rgba == nullptr) {
        ESP_LOGE(TAG, "stb decode failed: %s", th08_stbi_failure_reason());
        return false;
    }
    const bool result = runtime.put_image(name, u32(width), u32(height), rgba,
                                          u32(width) * u32(height) * 4u);
    th08_stbi_image_free(rgba);
    return result;
}

bool sdl_decode_rgba(const u8* bytes, u32 size, u32& width, u32& height,
                     std::vector<u8>& rgba) {
    if (bytes == nullptr || size == 0) {
        return false;
    }
    int w = 0;
    int h = 0;
    int channels = 0;
    auto* pixels = th08_stbi_load_from_memory(bytes, int(size), &w, &h, &channels, 4);
    if (pixels == nullptr) {
        return false;
    }
    width = u32(w);
    height = u32(h);
    rgba.assign(pixels, pixels + std::size_t(w) * std::size_t(h) * 4u);
    th08_stbi_image_free(pixels);
    return true;
}

u32 sdl_game_time() {
    return u32(esp_timer_get_time() / 1000);
}


namespace {
bool load_font_table(const char* path, const unsigned char* begin,
                     const unsigned char* end, std::vector<u8>& bytes) {
    if (sdl_read_file(path, bytes) && !bytes.empty()) {
        return true;
    }
    bytes.assign(begin, end);
    return !bytes.empty();
}
}  // namespace

bool BrowserRuntime::native_fonts() {
    std::vector<u8> cp932;
    std::vector<u8> blend;
    const bool have_cp932 = load_font_table(
        "/fonts/cp932.bin", cp932_bin_start, cp932_bin_end, cp932);
    const bool have_blend = load_font_table(
        "/fonts/blend.bin", blend_bin_start, blend_bin_end, blend);
    if (!have_cp932 || !have_blend) {
        ESP_LOGE(TAG, "字体表缺失 cp932=%d blend=%d", int(have_cp932),
                 int(have_blend));
        return false;
    }
    return put_font(0, cp932.data(), u32(cp932.size())) &&
           put_font(1, blend.data(), u32(blend.size()));
}

u32 BrowserRuntime::native_font_steps() { return 0; }

bool BrowserRuntime::native_font_step(u32) { return true; }

void esp_th08_load_saves(BrowserRuntime& runtime) {
    const auto put_file = [&runtime](const char* name) {
        std::vector<u8> bytes;
        if (sdl_read_file(esp_th08_save_path(name).c_str(), bytes)) {
            runtime.put(name, bytes.data(), u32(bytes.size()));
        }
    };
    put_file("score.dat");
    put_file("th08.cfg");

    DIR* dir = opendir(std::string(kSave).append("/replay").c_str());
    if (dir == nullptr) {
        return;
    }
    while (auto* entry = readdir(dir)) {
        const std::string name(entry->d_name);
        if (name.size() < 5 || name.substr(name.size() - 4) != ".rpy") {
            continue;
        }
        const auto relative = std::string("replay/") + name;
        std::vector<u8> bytes;
        if (sdl_read_file(esp_th08_save_path(relative.c_str()).c_str(), bytes)) {
            runtime.put(relative.c_str(), bytes.data(), u32(bytes.size()));
        }
    }
    closedir(dir);
}

FileDevice& esp_file_device() {
    static SdFiles files;
    return files;
}

std::unique_ptr<ArchiveSource> esp_open_archive() {
    const auto root = esp_th08_data_path("th08.dat");
    auto source = std::make_unique<SdArchiveSource>(root);
    u8 probe[16]{};
    if (source->size() >= sizeof(probe)) {
        source->read(0, probe, sizeof(probe));
        ESP_LOGI(TAG, "归档头: %02x %02x %02x %02x %02x %02x %02x %02x",
                 probe[0], probe[1], probe[2], probe[3], probe[4], probe[5],
                 probe[6], probe[7]);
    }
    if (source->size() == 0) {
        ESP_LOGE(TAG, "无法打开 %s", root.c_str());
        return {};
    }
    ESP_LOGI(TAG, "归档: %s (%u bytes)", root.c_str(), unsigned(source->size()));
    return source;
}

bool esp_th08_light_resource(const char* name, const u8** data, u32* size) {
#ifdef TH08_HAS_LIGHT_PACK
    extern const unsigned char th08_light_pack_start[] asm("_binary_th08_light_pack_bin_start");
    if (name == nullptr || data == nullptr || size == nullptr) {
        return false;
    }
    const u8* cursor = th08_light_pack_start;
    if (std::memcmp(cursor, "TH08LITE", 8) != 0) {
        return false;
    }
    cursor += 8;
    const auto count = *reinterpret_cast<const u32*>(cursor);
    cursor += 4;
    for (u32 i = 0; i < count; ++i) {
        const u16 name_size = *reinterpret_cast<const u16*>(cursor);
        cursor += 2;
        const u32 data_size = *reinterpret_cast<const u32*>(cursor);
        cursor += 4;
        const char* entry_name = reinterpret_cast<const char*>(cursor);
        cursor += name_size;
        if (std::strlen(name) == name_size && std::memcmp(entry_name, name, name_size) == 0) {
            *data = cursor;
            *size = data_size;
            return true;
        }
        cursor += data_size;
    }
#else
    (void)name;
    (void)data;
    (void)size;
#endif
    return false;
}

}  // namespace th08
