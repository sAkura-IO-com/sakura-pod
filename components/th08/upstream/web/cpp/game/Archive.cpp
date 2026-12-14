#include "Archive.hpp"
#include "ResourceCrypt.hpp"
#include <cstdio>
#ifdef TH_ESP32
#include "esp_log.h"
#include <cstdio>
#endif
namespace th08 {
namespace {
u32 word(const u8* p) noexcept {return u32(p[0])|(u32(p[1])<<8)|(u32(p[2])<<16)|(u32(p[3])<<24);}
char lower(char c) noexcept {return c>='A'&&c<='Z'?c+('a'-'A'):c;}
bool equal(const std::string& a,const char* b) noexcept {
    for(char c:a){if(!*b||lower(c)!=lower(*b++))return false;}return !*b;
}
}
bool Archive::open(const u8* bytes,u32 size) {
    close();source=bytes;source_size=size;if(open_index())return true;close();return false;
}
bool Archive::open(ArchiveSource& input){close();stream=&input;source_size=input.size();
#ifdef TH_ESP32
    std::printf("TH08 archive open size=%u\n", unsigned(source_size));
#endif
    if(open_index())return true;close();return false;}
bool Archive::read_source(u32 offset,u8* output,u32 count){if(offset>source_size||count>source_size-offset)return false;if(stream)return stream->read(offset,output,count);if(!source)return false;std::memcpy(output,source+offset,count);return true;}
bool Archive::open_index(){
    const auto size=source_size;u8 bytes[16]{};if(!read_source(0,bytes,16))return false;
#ifdef TH_ESP32
    ESP_LOGI("th08_archive", "probe %02x %02x %02x %02x", bytes[0], bytes[1], bytes[2], bytes[3]);
#endif
    if(std::memcmp(bytes,"PBGZ",4))return false;
    u8 header[12];resource_crypt(bytes+4,header,12,{0x1b,0x37,12,0x400},false);
    const u32 count=word(header)-123456,offset=word(header+4)-345678,unpacked=word(header+8)-567891;
#ifdef TH_ESP32
    ESP_LOGI("th08_archive", "index count=%u offset=%u unpacked=%u size=%u", count, offset, unpacked, size);
#endif
    // Validate lengths before allocating or accessing externally supplied files.
    if(!count||count>100000||offset<16||offset>=size||unpacked>64*1024*1024||unpacked<count*13)return false;
    std::vector<u8> encoded(size-offset),compressed(size-offset),table(unpacked);
    if(!read_source(offset,encoded.data(),encoded.size()))return false;
    resource_crypt(encoded.data(),compressed.data(),compressed.size(),{0x3e,0x9b,0x80,0x400},false);
    u32 written=0;if(!codec.decode(compressed.data(),compressed.size(),table.data(),table.size(),written))return false;
    std::vector<ArchiveEntry> parsed;parsed.reserve(count);
    u32 cursor=0;
    for(u32 i=0;i<count;++i){
        const u32 start=cursor;while(cursor<written&&table[cursor])++cursor;
        if(cursor==written||written-cursor<13)return false;
        ArchiveEntry entry;entry.name.assign(reinterpret_cast<const char*>(table.data()+start),cursor-start);++cursor;
        entry.offset=word(table.data()+cursor);entry.size=word(table.data()+cursor+4);entry.unknown=word(table.data()+cursor+8);cursor+=12;
        if(entry.offset<16||entry.offset>=offset||entry.size>64*1024*1024)return false;
        if(!parsed.empty()){if(entry.offset<parsed.back().offset)return false;parsed.back().compressed=entry.offset-parsed.back().offset;}
        parsed.push_back(std::move(entry));
    }
    parsed.back().compressed=offset-parsed.back().offset;
    entries.swap(parsed);return true;
}
const ArchiveEntry* Archive::find(const char* name) const noexcept {
    for(const auto& entry:entries)if(equal(entry.name,name))return &entry;return nullptr;
}
bool Archive::extract_to_file(const char* name,const char* path){
    const auto* entry=find(name);if(!entry||!path){
#ifdef TH_ESP32
        std::printf("TH08 extract missing entry: %s\n",name?name:"(null)");
#endif
        return false;}
    std::FILE* file=std::fopen(path,"wb");if(!file){
#ifdef TH_ESP32
        std::printf("TH08 extract fopen failed: %s\n",path);
#endif
        return false;}
    // A 64 KB default buffer cannot be allocated once the internal heap is
    // fragmented; provide a small stack buffer so streaming extraction never
    // depends on a large stdio allocation.
    u8 io_buffer[4096];
    std::setvbuf(file,reinterpret_cast<char*>(io_buffer),_IOFBF,sizeof(io_buffer));
    const u32 offset=entry->offset,length=entry->compressed;u32 consumed=0,position=0,available=0;u8 buffer[4096]{};
    auto next=[&](u8& value){
        if(position>=available){const u32 chunk=std::min<u32>(sizeof(buffer),length-consumed);if(!chunk||!read_source(offset+consumed,buffer,chunk))return false;consumed+=chunk;available=chunk;position=0;}
        value=buffer[position++];return true;
    };
    Lzss local;const bool ok=local.decode_file_stream(next,file);std::fclose(file);
#ifdef TH_ESP32
    if(!ok)std::printf("TH08 extract decode failed: %s compressed=%u size=%u\n",name,unsigned(length),unsigned(entry->size));
#endif
    return ok;
}

bool Archive::read(const char* name,std::vector<u8>& output,bool decrypt) {
    const auto* entry=find(name);if(!entry)return false;
#ifdef TH_ESP32
    if(entry->size>300*1024)std::printf("TH08 archive read %s size=%u\n",entry->name.c_str(),unsigned(entry->size));
#endif
    output.assign(entry->size,0);u32 written=0;
    if(stream){
        // Decode straight from the SD archive into the caller buffer. Keeping a
        // second compressed copy would double the cost of every large asset.
        const u32 offset=entry->offset,length=entry->compressed;u32 consumed=0,position=0,available=0;u8 buffer[4096]{};
        auto next=[&](u8& value){
            if(position>=available){const u32 chunk=std::min<u32>(sizeof(buffer),length-consumed);if(!chunk||!read_source(offset+consumed,buffer,chunk))return false;consumed+=chunk;available=chunk;position=0;}
            value=buffer[position++];return true;
        };
        if(!codec.decode_stream(next,output.data(),entry->size,written)){output.clear();return false;}
    }else{
        const u8* input=source?source+entry->offset:nullptr;
        if(!input||!codec.decode(input,entry->compressed,output.data(),output.size(),written)){output.clear();return false;}
    }
    if(written!=entry->size){output.clear();return false;}
    return !decrypt||resource_unwrap(output);
}
}
