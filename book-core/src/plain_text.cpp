#include "book/core/plain_text.h"
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <utility>
namespace bookcore::plaintext {
namespace {
struct Scalar {char32_t value;std::size_t begin,end;};
Scalar scalar(std::string_view value,std::size_t& at) {
    const auto start=at;auto first=static_cast<unsigned char>(value[at++]);char32_t cp=first;unsigned rest=0;
    if(first<128){}
    else if(first>=194&&first<=223){cp=first&31;rest=1;}
    else if(first>=224&&first<=239){cp=first&15;rest=2;}
    else if(first>=240&&first<=244){cp=first&7;rest=3;}
    else throw std::invalid_argument("Invalid UTF-8 TXT input");
    if(rest>value.size()-at)throw std::invalid_argument("Truncated UTF-8 TXT input");
    for(unsigned n=0;n<rest;n++){auto byte=static_cast<unsigned char>(value[at++]);if(byte<128||byte>191)throw std::invalid_argument("Invalid TXT continuation");cp=(cp<<6)|(byte&63);}
    if((rest==1&&cp<128)||(rest==2&&cp<2048)||(rest==3&&cp<65536)||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))throw std::invalid_argument("Invalid TXT scalar");
    return {cp,start,at};
}
bool ascii_space(char32_t c){return c==32||(c>=9&&c<=13);}
bool numeral(char32_t c) {return (c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||std::u32string_view(U"零〇一二三四五六七八九十百千万").find(c)!=std::u32string_view::npos;}
bool heading(std::string_view line,const std::vector<Scalar>& prefix) {
    for(const auto& first:prefix)if(first.value==U'第') {
        auto at=first.end;
        auto spaces=[&] {while(at<line.size()){auto end=at;auto cp=scalar(line,end).value;if(!ascii_space(cp))break;at=end;}};
        spaces();unsigned digits=0;
        while(at<line.size()){auto end=at;auto cp=scalar(line,end).value;if(!numeral(cp))break;digits++;at=end;}
        if(digits<1||digits>7)continue;spaces();
        if(at<line.size()&&std::u32string_view(U"章节卷集部篇回").find(scalar(line,at).value)!=std::u32string_view::npos)return true;
    }return false;
}
std::string escape(std::string_view value) {
    std::string out;out.reserve(value.size());
    for(unsigned char c:value) switch(c) {
        case '&':out+="&amp;";break;case '<':out+="&lt;";break;case '>':out+="&gt;";break;case '"':out+="&quot;";break;
        default:if(c>=32||c=='\t')out+=static_cast<char>(c);
    }return out;
}
}
bool whitespace(char32_t c) {
    return (c>=9&&c<=13)||(c>=28&&c<=32)||c==160||c==5760||(c>=8192&&c<=8202)||c==8232||c==8233||c==8239||c==8287||c==12288;
}
std::vector<Chapter> materialize(std::string_view utf8,const Limits& limits) {
    if(utf8.size()>limits.source_bytes)throw std::length_error("TXT source exceeds budget");
    std::vector<Chapter> result;std::size_t total=0;
    auto append=[&](const std::string& text){if(result.back().html.size()+text.size()>limits.chapter_bytes||total+text.size()>limits.total_bytes)throw std::length_error("TXT generated HTML exceeds budget");result.back().html+=text;total+=text.size();};
    auto start=[&](std::string title){
        if(!result.empty())append("</body></html>");
        if(result.size()>=limits.chapters)throw std::length_error("TXT chapter count exceeds budget");
        auto number=std::to_string(result.size());number.insert(0,number.size()<5?5-number.size():0,'0');
        result.push_back({std::move(title),"chapter-"+number+".xhtml",{}});
        const auto escaped=escape(result.back().title);
        append("<?xml version=\"1.0\" encoding=\"UTF-8\"?><html xmlns=\"http://www.w3.org/1999/xhtml\"><head><meta charset=\"UTF-8\"/><title>"+escaped+"</title></head><body><h2>"+escaped+"</h2>");
    };
    auto line=[&](std::string_view raw){
        if(raw.starts_with("\xef\xbb\xbf"))raw.remove_prefix(3);
        std::vector<Scalar> prefix;prefix.reserve(11);std::size_t begin=raw.size(),end=0;bool dot=true;
        for(std::size_t at=0;at<raw.size();) {
            auto cp=scalar(raw,at);if(prefix.size()<11)prefix.push_back(cp);
            if(cp.value==0x85||cp.value==0x2028||cp.value==0x2029)dot=false;
            if(!whitespace(cp.value)){begin=std::min(begin,cp.begin);end=cp.end;}
        }
        const auto text=begin<end?raw.substr(begin,end-begin):std::string_view{};
        if(dot&&heading(raw,prefix))start(std::string(text));
        else if(!text.empty()){if(result.empty())start("正文");append("<p>"+escape(text)+"</p>");}
    };
    for(std::size_t begin=0;begin<utf8.size();) {
        auto end=utf8.find_first_of("\r\n",begin);
        if(end==std::string_view::npos){line(utf8.substr(begin));break;}
        line(utf8.substr(begin,end-begin));begin=end+1;if(utf8[end]=='\r'&&begin<utf8.size()&&utf8[begin]=='\n')begin++;
    }
    if(result.empty())start("正文");append("</body></html>");return result;
}
}
