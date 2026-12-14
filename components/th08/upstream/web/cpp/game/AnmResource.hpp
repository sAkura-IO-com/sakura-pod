#pragma once
#include "AnmExecutor.hpp"
#include "TexturePixels.hpp"
#include <string>
#include <vector>
namespace th08 {
struct AnmTextureSource {
    u32 width=0,height=0,format=0,color_key=0,priority=0;
    u32 pixel_offset=0,pixel_size=0,pixel_format=0,pixel_width=0,pixel_height=0;
    u32 first_sprite=0,sprite_count=0;
    bool embedded=false,empty=false;
    std::string name;
    std::vector<u8> pixels;
    TexturePixels decoded;
};
class AnmResource {
public:
    bool load(i32 index,const u8* bytes,u32 size);
    bool load_mapped(i32 index,const u8* bytes,u32 size);
    bool load_stream(i32 index,const char* path,bool force16=true);
    void clone_from(const AnmResource&,i32 index);
    // Drop the compressed ANM image after every texture is materialized.
    // Scripts are copied into an aligned compact buffer and repointed.
    void compact();
    bool configure_texture(u32 index,u32 handle,u32 actual_width,u32 actual_height);
    AnmLoaded& view() noexcept {return loaded;}
    const std::vector<AnmTextureSource>& textures() const noexcept {return sources;}
    TexturePixels take_decoded(u32 index){return index<sources.size()?std::move(sources[index].decoded):TexturePixels{};}
    const std::vector<u8>& data() const noexcept {return raw;}
    const u8* content() const noexcept {return mapped?mapped:raw.data();}
    const auto& sprite_rects() const noexcept {return sprite_sources;}
    u32 script_count() const noexcept {return script_pointers.size();}
private:
    bool parse(i32 index,const u8* bytes,u32 size,bool copy);
    struct SpriteSource {float x,y,width,height;};
    AnmLoaded loaded;
    std::vector<u8> raw;
    const u8* mapped=nullptr;u32 mapped_size=0;
    std::vector<u32> script_storage;
    std::vector<AnmTextureSource> sources;
    std::vector<SpriteSource> sprite_sources;
    std::vector<AnmLoadedSprite> sprites;
    std::vector<AnmRawInstr*> script_pointers;
};
}
