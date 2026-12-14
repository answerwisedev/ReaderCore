#include "book/core/font_names.h"
#include <algorithm>
#include <stdexcept>

namespace bookcore::fonts {
namespace {
class Bytes {
    const std::uint8_t* p;
public:
    std::size_t size;
    Bytes(const std::uint8_t* data, std::size_t length) : p(data), size(length) {}
    void range(std::size_t offset, std::size_t length) const {
        if (offset>size || length>size-offset) throw std::invalid_argument("Truncated font metadata");
    }
    std::uint16_t u16(std::size_t at) const {
        range(at,2); return (std::uint16_t(p[at])<<8)|p[at+1];
    }
    std::uint32_t u32(std::size_t at) const {
        range(at,4); return (std::uint32_t(u16(at))<<16)|u16(at+2);
    }
    Bytes slice(std::size_t at, std::size_t length) const { range(at,length); return {p+at,length}; }
    std::uint8_t at(std::size_t offset) const { range(offset,1); return p[offset]; }
};
void utf8(std::string& result, std::uint32_t c) {
    if (c<0x80) result+=char(c);
    else if (c<0x800) { result+=char(0xc0|(c>>6)); result+=char(0x80|(c&63)); }
    else if (c<0x10000) {
        result+=char(0xe0|(c>>12)); result+=char(0x80|((c>>6)&63)); result+=char(0x80|(c&63));
    } else {
        result+=char(0xf0|(c>>18)); result+=char(0x80|((c>>12)&63));
        result+=char(0x80|((c>>6)&63)); result+=char(0x80|(c&63));
    }
}
std::string decode(Bytes bytes, bool unicode) {
    if (bytes.size>4096 || (unicode && bytes.size%2)) return {};
    std::string result;
    for (std::size_t i=0;i<bytes.size;i+=unicode?2:1) {
        std::uint32_t c=unicode ? bytes.u16(i) : bytes.at(i);
        if (c<32 || c==127 || (!unicode && c>=128)) return {};
        if (c>=0xd800 && c<=0xdbff) {
            if (i+4>bytes.size) return {};
            const auto low=bytes.u16(i+2);
            if (low<0xdc00 || low>0xdfff) return {};
            c=0x10000+((c-0xd800)<<10)+(low-0xdc00); i+=2;
        } else if(c>=0xdc00 && c<=0xdfff) return {};
        utf8(result,c);
    }
    return result;
}
void unique(std::vector<std::string>& values, const std::string& value) {
    if (!value.empty() && std::find(values.begin(),values.end(),value)==values.end()) {
        if(values.size()>=128) throw std::invalid_argument("Font face name count limit");
        values.push_back(value);
    }
}
}
std::vector<std::string> local_names(const std::uint8_t* data, std::size_t size, std::uint32_t index) {
    if (!data || size<12 || size>256*1024*1024) throw std::invalid_argument("Font metadata size limit");
    Bytes font(data,size);
    std::size_t face=0;
    if (font.u32(0)==0x74746366) { // ttcf; table offsets remain relative to the file, not this face.
        const auto version=font.u32(4), count=font.u32(8);
        if ((version!=0x10000 && version!=0x20000) || count==0 || count>4096 || index>=count)
            throw std::invalid_argument("Invalid font collection index/header");
        font.range(12,std::size_t(count)*4);
        face=font.u32(12+std::size_t(index)*4);
    } else if(index!=0) throw std::invalid_argument("Non-collection font index must be zero");
    const auto signature=font.u32(face);
    if(signature!=0x10000 && signature!=0x4f54544f && signature!=0x74727565)
        throw std::invalid_argument("Unsupported SFNT signature");
    const auto tables=font.u16(face+4);
    if(tables>256) throw std::invalid_argument("Font table count limit");
    font.range(face+12,std::size_t(tables)*16);
    std::size_t offset=0, length=0;
    bool found=false;
    for(std::size_t i=0;i<tables;i++) {
        const auto record=face+12+i*16;
        if(font.u32(record)==0x6e616d65) {
            if(found) throw std::invalid_argument("Duplicate font name table");
            found=true; offset=font.u32(record+8); length=font.u32(record+12);
        }
    }
    if(!found) return {};
    if(length>1024*1024) throw std::invalid_argument("Font name table size limit");
    const auto names=font.slice(offset,length);
    const auto format=names.u16(0), count=names.u16(2), storage=names.u16(4);
    if(format>1 || count>4096) throw std::invalid_argument("Unsupported font name header");
    names.range(6,std::size_t(count)*12);
    std::size_t records_end=6+std::size_t(count)*12;
    std::vector<std::string> languages;
    if(format==1) {
        const auto language_count=names.u16(records_end);
        if(language_count>256) throw std::invalid_argument("Font language count limit");
        names.range(records_end+2,std::size_t(language_count)*4);
        for(std::size_t i=0;i<language_count;i++) {
            const auto r=records_end+2+i*4;
            languages.push_back(decode(names.slice(std::size_t(storage)+names.u16(r+2),names.u16(r)),true));
        }
        records_end+=2+std::size_t(language_count)*4;
    }
    if(storage<records_end || storage>names.size) throw std::invalid_argument("Invalid font name string storage");
    std::vector<std::string> postscript, english;
    std::string first_full;
    for(std::size_t i=0;i<count;i++) {
        const auto r=6+i*12;
        const auto platform=names.u16(r), encoding=names.u16(r+2), language=names.u16(r+4), id=names.u16(r+6);
        if(id!=4 && id!=6) continue;
        const bool unicode=platform==0 || (platform==3 && (encoding==0 || encoding==1 || encoding==10));
        if(!unicode && !(platform==1 && encoding==0)) continue;
        const auto value=decode(names.slice(std::size_t(storage)+names.u16(r+10),names.u16(r+8)),unicode);
        if(value.empty()) continue;
        if(id==6) { unique(postscript,value); continue; }
        if(first_full.empty()) first_full=value;
        bool us=(platform==3 && language==0x409) || (platform==1 && language==0);
        if(language>=0x8000 && std::size_t(language-0x8000)<languages.size()) {
            auto tag=languages[language-0x8000];
            std::transform(tag.begin(),tag.end(),tag.begin(),[](unsigned char c){return c>='A'&&c<='Z'?c+32:c;});
            us=tag=="en-us";
        }
        if(us) unique(english,value);
    }
    // CSS forbids matching localized full names when a US English name exists,
    // and forbids synthesizing a face key from family name + subfamily name.
    if(english.empty()) unique(english,first_full);
    for(const auto& name : english) unique(postscript,name);
    return postscript;
}
}
