#include "AnmResource.hpp"
#include <cstdio>
namespace th08 {
namespace {
u32 word(const u8* p){return u32(p[0])|(u32(p[1])<<8)|(u32(p[2])<<16)|(u32(p[3])<<24);}
float value(const u8* p){float v;std::memcpy(&v,p,4);return v;}
}
bool AnmResource::load(i32 index,const u8* bytes,u32 size){return parse(index,bytes,size,true);}
bool AnmResource::load_mapped(i32 index,const u8* bytes,u32 size){return parse(index,bytes,size,false);}
bool AnmResource::parse(i32 index,const u8* bytes,u32 size,bool copy){
    loaded={};raw.clear();mapped=nullptr;mapped_size=0;sources.clear();sprite_sources.clear();sprites.clear();script_pointers.clear();
    if(index<0||index>=256||size<64||size>64*1024*1024)return false;
    if(copy){raw.assign(bytes,bytes+size);bytes=raw.data();}
    else {mapped=bytes;mapped_size=size;}
    auto fail=[&](){loaded={};sources.clear();sprite_sources.clear();sprites.clear();script_pointers.clear();raw.clear();mapped=nullptr;mapped_size=0;return false;};
    u32 base=0;
    for(;;){
        if(size-base<64)return fail();const auto* entry=bytes+base;
        const u32 ns=word(entry),nt=word(entry+4),next=word(entry+56);
        const u32 span=next?next:size-base;
        if(span<64||span>size-base||ns>100000||nt>100000||u64(ns)*4+u64(nt)*8+64>span||word(entry+40)!=3)return fail();
        AnmTextureSource source;source.width=word(entry+12);source.height=word(entry+16);source.format=word(entry+20);source.color_key=word(entry+24);source.priority=word(entry+44);
        if(!source.width||!source.height||source.width>16384||source.height>16384)return fail();
        const u32 name_offset=word(entry+28);if(name_offset>=span)return fail();u32 end=name_offset;while(end<span&&entry[end])++end;if(end==span)return fail();source.name.assign(reinterpret_cast<const char*>(entry+name_offset),end-name_offset);
        source.embedded=entry[52]!=0;source.empty=!source.embedded&&!source.name.empty()&&source.name[0]=='@';
        if(source.embedded){const u32 offset=word(entry+48);if(offset>span||span-offset<16||std::memcmp(entry+offset,"THTX",4))return fail();const auto* texture=entry+offset;
            source.pixel_format=u32(texture[6])|(u32(texture[7])<<8);source.pixel_width=u32(texture[8])|(u32(texture[9])<<8);source.pixel_height=u32(texture[10])|(u32(texture[11])<<8);source.pixel_size=word(texture+12);source.pixel_offset=base+offset+16;
            if(source.pixel_size>span-offset-16)return fail();
        }
        source.first_sprite=sprite_sources.size();source.sprite_count=ns;
        for(u32 i=0;i<ns;++i){const u32 offset=word(entry+64+i*4);if(offset>span||span-offset<20)return fail();const auto* sprite=entry+offset;sprite_sources.push_back({value(sprite+4),value(sprite+8),value(sprite+12),value(sprite+16)});}
        for(u32 i=0;i<nt;++i){const u32 offset=word(entry+64+ns*4+i*8+4);if(offset>span||span-offset<8)return fail();
            u32 cursor=offset;bool terminated=false;
            while(cursor<=span-8){const auto* instruction=reinterpret_cast<const AnmRawInstr*>(entry+cursor);if(instruction->opcode==-1){terminated=true;break;}if(instruction->instructionSize<8||instruction->instructionSize>span-cursor)return fail();cursor+=instruction->instructionSize;}
            if(!terminated)return fail();script_pointers.push_back(reinterpret_cast<AnmRawInstr*>(const_cast<u8*>(bytes)+base+offset));
        }
        sources.push_back(std::move(source));if(!next)break;base+=next;
    }
    sprites.resize(sprite_sources.size());loaded.anmIdx=index;loaded.rawData=const_cast<u8*>(bytes);loaded.totalEntries=sources.size();loaded.spriteCount=sprites.size();loaded.scriptCount=script_pointers.size();loaded.sprites=sprites.data();loaded.scripts=script_pointers.data();
    for(u32 i=0;i<sources.size();++i)configure_texture(i,0,sources[i].width,sources[i].height);
    return true;
}
bool AnmResource::load_stream(i32 index,const char* path,bool force16){
    loaded={};raw.clear();sources.clear();sprite_sources.clear();sprites.clear();script_pointers.clear();script_storage.clear();
    std::FILE* file=std::fopen(path,"rb");if(!file)return false;
    std::fseek(file,0,SEEK_END);const long end=std::ftell(file);std::fseek(file,0,SEEK_SET);
    if(index<0||index>=256||end<64||end>64*1024*1024){std::fclose(file);return false;}
    const u32 size=u32(end);
    std::vector<u8> cache(64*1024);u32 cache_base=0,cache_size=0;
    auto read_at=[&](u32 offset,u8* out,u32 count){
        if(offset>size||count>size-offset)return false;
        if(count<=cache.size()&&offset>=cache_base&&offset+count<=cache_base+cache_size){std::memcpy(out,cache.data()+(offset-cache_base),count);return true;}
        if(count>cache.size()){
            if(std::fseek(file,long(offset),SEEK_SET)!=0)return false;
            return std::fread(out,1,count,file)==count;
        }
        cache_base=offset;cache_size=std::min<u32>(u32(cache.size()),size-offset);
        if(std::fseek(file,long(cache_base),SEEK_SET)!=0)return false;
        if(std::fread(cache.data(),1,cache_size,file)!=cache_size)return false;
        std::memcpy(out,cache.data(),count);return true;
    };
    auto fail=[&](){loaded={};sources.clear();sprite_sources.clear();sprites.clear();script_pointers.clear();script_storage.clear();std::fclose(file);return false;};
    std::vector<u32> script_words;std::vector<u32> script_offsets;
    std::vector<u8> chunk;
    u32 base=0,entry_index=0;
    for(;;){entry_index++;
        u8 h[64]{};if(!read_at(base,h,64))return fail();
        const u32 ns=word(h),nt=word(h+4),next=word(h+56);const u32 span=next?next:size-base;
        if(span<64||span>size-base||ns>100000||nt>100000||u64(ns)*4+u64(nt)*8+64>span||word(h+40)!=3)return fail();
        AnmTextureSource source;source.width=word(h+12);source.height=word(h+16);source.format=word(h+20);source.color_key=word(h+24);source.priority=word(h+44);
        if(!source.width||!source.height||source.width>16384||source.height>16384)return fail();
        const u32 name_offset=word(h+28);if(name_offset>=span)return fail();const u32 name_len=std::min<u32>(4096,span-name_offset);std::vector<u8> name(name_len);if(!read_at(base+name_offset,name.data(),name_len))return fail();
        u32 endn=0;while(endn<name_len&&name[endn])++endn;if(endn==name_len)return fail();source.name.assign(reinterpret_cast<const char*>(name.data()),endn);
        source.embedded=h[52]!=0;source.empty=!source.embedded&&!source.name.empty()&&source.name[0]=='@';
        if(source.embedded){const u32 offset=word(h+48);if(offset>span||span-offset<16)return fail();u8 texture[16]{};if(!read_at(base+offset,texture,16)||std::memcmp(texture,"THTX",4))return fail();
            source.pixel_format=u32(texture[6])|(u32(texture[7])<<8);source.pixel_width=u32(texture[8])|(u32(texture[9])<<8);source.pixel_height=u32(texture[10])|(u32(texture[11])<<8);source.pixel_size=word(texture+12);source.pixel_offset=base+offset+16;
            if(source.pixel_size>span-offset-16)return fail();
            // Convert each embedded atlas straight from the extracted archive
            // into its final 16-bit surface. Reading the whole THTX block into
            // RAM first would keep a second 512 KB copy alive per texture.
            const u32 pw=source.pixel_width,ph=source.pixel_height;
            const u32 src_format=TexturePixels::anm_format(source.pixel_format,false);
            u32 dst_format=TexturePixels::anm_format(source.format,force16);
            if(source.format==0&&!force16)dst_format=21;
            const auto src_desc=TexturePixels::describe(src_format);
            const auto dst_desc=TexturePixels::describe(dst_format);
            if(!src_desc.bytes||!dst_desc.bytes||!pw||!ph||u64(pw)*u64(ph)*u64(src_desc.bytes)>source.pixel_size)return fail();
#ifdef TH_ESP32
            // configure_texture() rescales sprite rectangles, so large gameplay
            // atlases retain their layout at half resolution. Keep title01's
            // existing policy unchanged; only gameplay textures are reduced.
            const bool portrait=force16&&pw>=512&&ph>=512&&
                source.name.compare(0,16,"data/title/sl_pl")==0&&
                source.name.find("sl_pltxt")==std::string::npos;
            const bool keep_full=index==0||index==1||index==3||index==10||index==14;
            const bool halve=force16&&!keep_full&&u64(pw)*ph>=256u*256u&&pw>=2&&ph>=2&&
                (index!=20||portrait);
#else
            const bool halve=false;
#endif
            const u32 dw=halve?pw/2:pw,dh=halve?ph/2:ph;
            if(!source.decoded.create(dw,dh,dst_format))return fail();
            const size_t row_bytes=size_t(pw)*src_desc.bytes;
            if(chunk.size()<row_bytes)chunk.resize(row_bytes);
            for(u32 dy=0;dy<dh;++dy){
                const u32 sy=halve?dy*2:dy;
                if(!read_at(source.pixel_offset+size_t(sy)*row_bytes,chunk.data(),u32(row_bytes)))return fail();
                u8* out=source.decoded.pixels.data()+size_t(dy)*dw*dst_desc.bytes;
                if(halve){
                    for(u32 dx=0;dx<dw;++dx)
                        if(!TexturePixels::convert(out+size_t(dx)*dst_desc.bytes,dst_format,chunk.data()+size_t(dx*2)*src_desc.bytes,src_format,1))return fail();
                }else if(!TexturePixels::convert(out,dst_format,chunk.data(),src_format,dw))return fail();
            }
#ifdef TH_ESP32
            std::printf("TH08 anm tex %u %ux%u%s src=%u dst=%u bytes=%u\n",unsigned(entry_index),unsigned(pw),unsigned(ph),halve?"->half":"",unsigned(src_format),unsigned(dst_format),unsigned(source.decoded.pixels.size()));
#endif
        }
        source.first_sprite=sprite_sources.size();source.sprite_count=ns;
        for(u32 i=0;i<ns;++i){u8 off[4]{};if(!read_at(base+64+i*4,off,4))return fail();const u32 offset=word(off);if(offset>span||span-offset<20)return fail();u8 sprite[20];if(!read_at(base+offset,sprite,20))return fail();sprite_sources.push_back({value(sprite+4),value(sprite+8),value(sprite+12),value(sprite+16)});}
        // Scripts from every texture entry share script_words/script_storage.
        // Keep their offsets across entries; clearing here would expose only
        // the final entry's scripts while callers still index the full ANM.
        script_offsets.reserve(script_offsets.size()+nt);
        for(u32 i=0;i<nt;++i){u8 off[4]{};if(!read_at(base+64+ns*4+i*8+4,off,4))return fail();const u32 offset=word(off);if(offset>span||span-offset<8)return fail();
            u32 cursor=base+offset;u32 word_start=u32(script_words.size());bool terminated=false;
            for(;;){u8 ih[8];if(!read_at(cursor,ih,8))return fail();const i16 opcode=i16(word(ih));const u16 instruction_size=u16(word(ih)>>16);if(opcode==-1){for(u32 k=0;k<2;++k){u32 v=0;std::memcpy(&v,ih+k*4,4);script_words.push_back(v);}terminated=true;break;}if(instruction_size<8||instruction_size>span-(cursor-base))return fail();
                for(u32 k=0;k<instruction_size;k+=4){u8 word_bytes[4]{};if(!read_at(cursor+k,word_bytes,4))return fail();u32 v=0;std::memcpy(&v,word_bytes,4);script_words.push_back(v);}cursor+=instruction_size;}
            if(!terminated)return fail();script_offsets.push_back(word_start);
        }
        sources.push_back(std::move(source));if(!next)break;base+=next;
    }
    script_storage=std::move(script_words);script_pointers.resize(script_offsets.size());for(u32 i=0;i<script_offsets.size();++i)script_pointers[i]=reinterpret_cast<AnmRawInstr*>(script_storage.data()+script_offsets[i]);
    sprites.resize(sprite_sources.size());loaded.anmIdx=index;loaded.rawData=script_storage.empty()?reinterpret_cast<void*>(1):script_storage.data();loaded.totalEntries=sources.size();loaded.spriteCount=sprites.size();loaded.scriptCount=script_pointers.size();loaded.sprites=sprites.data();loaded.scripts=script_pointers.data();
    for(u32 i=0;i<sources.size();++i)configure_texture(i,0,sources[i].width,sources[i].height);
#ifdef TH_ESP32
    {u32 total=0;for(const auto& s:sources)total+=u32(s.decoded.pixels.size());
     std::printf("TH08 anm stream entries=%u textures=%u bytes=%u\n",unsigned(entry_index),unsigned(sources.size()),unsigned(total));}
#endif
    std::fclose(file);return true;
}

bool AnmResource::configure_texture(u32 index,u32 handle,u32 width,u32 height){
    if(index>=sources.size()||!width||!height)return false;const auto& source=sources[index];
    const float sx=(Extended::from_int64(width)/Extended::from_int64(source.width)).to_float(),sy=(Extended::from_int64(height)/Extended::from_int64(source.height)).to_float();
    for(u32 i=source.first_sprite;i<source.first_sprite+source.sprite_count;++i){const auto& raw=sprite_sources[i];auto& sprite=sprites[i];sprite={};sprite.anmIdx=loaded.anmIdx;sprite.texture=handle;sprite.width=width;sprite.height=height;sprite.scaleFactor={sx,sy};
        sprite.startPixelInclusive={Scalar::mul(raw.x,sx),Scalar::mul(raw.y,sy)};
        sprite.endPixelInclusive={((number(raw.x)+number(raw.width))*number(sx)).to_float(),((number(raw.y)+number(raw.height))*number(sy)).to_float()};
        sprite.uvStart={Scalar::div(sprite.startPixelInclusive.x,sprite.width),Scalar::div(sprite.startPixelInclusive.y,sprite.height)};
        sprite.uvEnd={Scalar::div(sprite.endPixelInclusive.x,sprite.width),Scalar::div(sprite.endPixelInclusive.y,sprite.height)};
        sprite.widthPx=((number(sprite.endPixelInclusive.x)-number(sprite.startPixelInclusive.x))/number(sx)).to_float();sprite.heightPx=((number(sprite.endPixelInclusive.y)-number(sprite.startPixelInclusive.y))/number(sy)).to_float();
    }
    return true;
}
void AnmResource::compact(){
    const u8* base=content();const u32 content_bytes=mapped?mapped_size:u32(raw.size());if(!base)return;
    std::vector<u32> storage;std::vector<u32> offsets;offsets.reserve(script_pointers.size());
    for(const auto* script:script_pointers){
        const auto* bytes=reinterpret_cast<const u8*>(script);u32 length=0;
        for(;;){const auto* ins=reinterpret_cast<const AnmRawInstr*>(bytes+length);if(ins->opcode==-1){length+=8;break;}if(ins->instructionSize<8||length+ins->instructionSize>content_bytes){return;}length+=ins->instructionSize;}
        offsets.push_back(u32(storage.size()));
        for(u32 i=0;i<length;i+=4){u32 value=0;std::memcpy(&value,bytes+i,4);storage.push_back(value);}
    }
    script_storage=std::move(storage);
    for(u32 i=0;i<script_pointers.size();++i)script_pointers[i]=reinterpret_cast<AnmRawInstr*>(script_storage.data()+offsets[i]);
    loaded.scripts=script_pointers.data();loaded.scriptCount=script_pointers.size();
    raw.clear();raw.shrink_to_fit();mapped=nullptr;mapped_size=0;
    // Non-null sentinel: AnmLoaded::SetSprite only tests this field.
    loaded.rawData=script_storage.empty()?reinterpret_cast<void*>(1):script_storage.data();
}

void AnmResource::clone_from(const AnmResource& source,i32 index){
    loaded=source.loaded;raw=source.raw;sources=source.sources;sprite_sources=source.sprite_sources;sprites=source.sprites;
    script_pointers.resize(source.script_pointers.size());
    for(u32 i=0;i<script_pointers.size();++i)script_pointers[i]=reinterpret_cast<AnmRawInstr*>(raw.data()+(reinterpret_cast<const u8*>(source.script_pointers[i])-source.raw.data()));
    loaded.anmIdx=index;loaded.rawData=raw.data();loaded.sprites=sprites.data();loaded.scripts=script_pointers.data();loaded.textures=nullptr;loaded.numberEntriesToBeLoaded=0;
    for(auto& sprite:sprites){sprite.anmIdx=index;sprite.texture=0;}
}
} // namespace th08
