#include "book/core/font_metrics.h"
#include <stdexcept>

namespace bookcore::fonts {
std::optional<float> typo_ascent_ratio(const std::uint8_t* data, std::size_t size,
                                      std::uint32_t index) {
    auto range = [&](std::size_t offset, std::size_t count) {
        if(!data || offset > size || count > size-offset)
            throw std::invalid_argument("Truncated font metrics table");
    };
    auto u16 = [&](std::size_t p) { range(p,2); return unsigned(data[p])<<8 | data[p+1]; };
    auto u32 = [&](std::size_t p) { range(p,4); return std::uint32_t(data[p])<<24 |
        std::uint32_t(data[p+1])<<16 | std::uint32_t(data[p+2])<<8 | data[p+3]; };
    std::size_t face=0;
    if(u32(0)==0x74746366) {
        const auto count=u32(8);
        if(count>4096 || index>=count) throw std::invalid_argument("Invalid font collection index");
        range(12,std::size_t(count)*4); face=u32(12+std::size_t(index)*4);
    } else if(index) throw std::invalid_argument("Non-collection font index");
    range(face,12);
    const auto signature=u32(face);
    if(signature!=0x00010000 && signature!=0x4f54544f && signature!=0x74727565)
        throw std::invalid_argument("Unsupported font metrics format");
    const auto count=u16(face+4);
    if(count>256) throw std::invalid_argument("Font table count limit");
    range(face+12,std::size_t(count)*16);
    std::optional<float> answer;
    bool found=false;
    for(unsigned i=0;i<count;++i) {
        const auto record=face+12+i*16;
        if(u32(record)!=0x4f532f32) continue; // OS/2
        if(found) throw std::invalid_argument("Duplicate OS/2 table");
        found=true;
        const auto offset=u32(record+8), length=u32(record+12);
        range(offset,length);
        if(length<72) return std::nullopt;
        const int ascent=static_cast<std::int16_t>(u16(std::size_t(offset)+68));
        const int descent=-static_cast<std::int16_t>(u16(std::size_t(offset)+70));
        if(ascent>0 && descent>=0) answer=float(ascent)/float(ascent+descent);
    }
    return answer;
}
}
