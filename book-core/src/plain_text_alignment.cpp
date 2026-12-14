#include "book/core/plain_text_alignment.h"
#include <algorithm>
#include <stdexcept>
namespace bookcore::plaintext {
namespace {
struct Scalar { uint32_t value; size_t begin, end; };
Scalar scalar(const std::string& text,size_t& at) {
    const auto start=at;const auto first=static_cast<unsigned char>(text.at(at++));uint32_t value=first;size_t rest=0;
    if(first<128) return {value,start,at};
    if(first>=194&&first<=223){value=first&31;rest=1;}
    else if(first>=224&&first<=239){value=first&15;rest=2;}
    else if(first>=240&&first<=244){value=first&7;rest=3;}
    else throw std::invalid_argument("TXT source node contains invalid UTF-8");
    if(rest>text.size()-at) throw std::invalid_argument("Truncated TXT source scalar");
    for(size_t n=0;n<rest;++n){const auto byte=static_cast<unsigned char>(text[at++]);if(byte<128||byte>191)throw std::invalid_argument("Invalid TXT continuation");value=(value<<6)|(byte&63);}
    if((rest==1&&value<128)||(rest==2&&value<2048)||(rest==3&&value<65536)||value>0x10ffff||(value>=0xd800&&value<=0xdfff))throw std::invalid_argument("Invalid TXT scalar");
    return {value,start,at};
}
bool ignored(uint32_t value) {
    // Kotlin whitespace plus the line-prefix BOM removed by PlainTextPublication.
    // No punctuation, replacement characters or ordinary letters are discarded.
    return (value>=9&&value<=13)||(value>=28&&value<=32)||value==160||value==5760||
           (value>=8192&&value<=8202)||value==8232||value==8233||value==8239||value==8287||value==12288||value==0xfeff;
}
struct Cursor {
    const std::vector<const bookcore::html::TextNode*>& nodes;size_t node=0,byte=0;
    std::optional<uint32_t> next(){while(node<nodes.size()){const auto& text=nodes[node]->text;if(byte==text.size()){++node;byte=0;continue;}const auto value=scalar(text,byte).value;if(!ignored(value))return value;}return {};}
};
}
std::vector<bookcore::html::TextNode> body_nodes(
    const bookcore::html::Scene& scene,const std::string& html,bool generated) {
    const auto body=html.find("<body>"),end=html.find("</body>",body==std::string::npos?0:body);
    if(body==std::string::npos||end==std::string::npos)throw std::invalid_argument("TXT cache body is not generated HTML");
    size_t from=body+6,synthetic_begin=0,synthetic_end=0;
    if(generated){const auto close=html.find("</h2>",from);if(html.compare(from,4,"<h2>")!=0||close==std::string::npos||close>end)throw std::invalid_argument("TXT chapter heading is missing");
        if(html.substr(from+4,close-from-4)=="正文"){synthetic_begin=from+4;synthetic_end=close;}from=close+5;}
    const std::string single="<div style='white-space:pre-wrap'>",quoted="<div style=\"white-space:pre-wrap\">";
    std::size_t wrapper=0;
    if(!generated) {if(html.compare(from,single.size(),single)==0)wrapper=single.size();else if(html.compare(from,quoted.size(),quoted)==0)wrapper=quoted.size();}
    if(wrapper) {const auto close=html.find("</div>",from+wrapper);if(close==std::string::npos||close+6!=end||html.find('<',from+wrapper)!=close)throw std::invalid_argument("Legacy TXT div is not generated text");}
    else for(size_t at=from;at<end;){if(html.compare(at,3,"<p>")!=0)throw std::invalid_argument("TXT cache contains authored elements");const auto close=html.find("</p>",at+3);if(close==std::string::npos||close>end||html.find('<',at+3)!=close)throw std::invalid_argument("TXT paragraph is not generated text");at=close+4;}
    std::vector<bookcore::html::TextNode> nodes;
    for(const auto& node:scene.text_nodes){if(node.html_source_begin<body+6||node.html_source_end>end||node.html_source_end<=node.html_source_begin)continue;
        if(synthetic_end&&node.html_source_begin>=synthetic_begin&&node.html_source_end<=synthetic_end)continue;nodes.push_back(node);}
    std::stable_sort(nodes.begin(),nodes.end(),[](const auto& a,const auto& b){return a.html_source_begin<b.html_source_begin;});
    uint32_t previous=body+6;for(const auto& node:nodes){if(node.html_source_begin<previous)throw std::invalid_argument("Overlapping TXT DOM source spans");previous=node.html_source_end;}return nodes;
}
PlainTextAlignment::PlainTextAlignment(const std::vector<bookcore::html::TextNode>& original,
    const std::vector<std::vector<bookcore::html::TextNode>>& chapters) {
    std::vector<const bookcore::html::TextNode*> before,after;size_t old_count=0;
    for(const auto& node:original){if(!node.id||!old_ids_.emplace(node.id,old_.size()).second)throw std::invalid_argument("Duplicate TXT source node");auto item=span(node,0,old_count);old_count+=item.count;old_.push_back(std::move(item));before.push_back(&node);}
    for(size_t chapter=0;chapter<chapters.size();++chapter){std::unordered_map<uint32_t,bool> ids;const auto begin=total_;
        for(const auto& node:chapters[chapter]){if(!node.id||!ids.emplace(node.id,true).second)throw std::invalid_argument("Duplicate TXT chapter node");auto item=span(node,chapter,total_);total_+=item.count;next_.push_back(std::move(item));after.push_back(&node);}chapter_limits_.push_back({begin,total_});}
    if(old_count!=total_)throw std::invalid_argument("TXT body text changed during chapter migration");
    Cursor old_cursor{before},new_cursor{after};while(true){const auto a=old_cursor.next(),b=new_cursor.next();if(a!=b)throw std::invalid_argument("TXT body sequence does not match");if(!a)break;}
}
PlainTextAlignment::Span PlainTextAlignment::span(const bookcore::html::TextNode& node,size_t chapter,size_t begin) {
    Span value{&node,chapter,begin,0,{{0,0}}};size_t scalars=0;
    for(size_t byte=0;byte<node.text.size();){if(!ignored(scalar(node.text,byte).value))++value.count;if(++scalars%256==0)value.checkpoints.push_back({byte,value.count});}return value;
}
std::optional<size_t> PlainTextAlignment::rank(bookcore::html::TextAnchor anchor) const {
    const auto found=old_ids_.find(anchor.node);if(found==old_ids_.end())return {};
    const auto& span=old_[found->second];if(anchor.offset>span.node->text.size())return {};
    auto checkpoint=std::upper_bound(span.checkpoints.begin(),span.checkpoints.end(),size_t(anchor.offset),[](size_t byte,const Checkpoint& at){return byte<at.byte;});--checkpoint;
    size_t value=span.begin+checkpoint->rank;for(size_t at=checkpoint->byte;at<anchor.offset;){const auto item=scalar(span.node->text,at);if(at>anchor.offset)return {};if(!ignored(item.value))++value;}return value;
}
std::optional<AlignedTextAnchor> PlainTextAlignment::at(size_t value,bool trailing) const {
    if(!total_||value>total_)return {};bool end=trailing&&value>0;
    size_t wanted=end?value-1:value;if(wanted==total_){wanted=total_-1;end=true;}
    auto found=std::upper_bound(next_.begin(),next_.end(),wanted,[](size_t rank,const Span& span){return rank<span.begin;});
    while(found!=next_.begin()){--found;if(found->count&&wanted>=found->begin&&wanted<found->begin+found->count)break;}
    if(!found->count||wanted<found->begin||wanted>=found->begin+found->count)return {};
    auto checkpoint=std::upper_bound(found->checkpoints.begin(),found->checkpoints.end(),wanted-found->begin,[](size_t rank,const Checkpoint& at){return rank<at.rank;});--checkpoint;
    size_t local=checkpoint->rank;for(size_t byte=checkpoint->byte;byte<found->node->text.size();){const auto item=scalar(found->node->text,byte);if(ignored(item.value))continue;if(found->begin+local++==wanted)return AlignedTextAnchor{found->chapter,{found->node->id,static_cast<uint32_t>(end?item.end:item.begin)}};}return {};
}
std::optional<AlignedTextAnchor> PlainTextAlignment::point(bookcore::html::TextAnchor anchor,bool trailing) const {
    const auto value=rank(anchor);return value?at(*value,trailing):std::nullopt;
}
std::vector<AlignedTextRange> PlainTextAlignment::range(bookcore::html::TextRange range) const {
    const auto first=rank(range.start),last=rank(range.end);std::vector<AlignedTextRange> result;
    if(!first||!last||*last<=*first)return result;
    const auto start=at(*first,false),end=at(*last,true);if(!start||!end)return result;
    for(size_t chapter=start->chapter;chapter<=end->chapter;++chapter){
        const auto [begin,finish]=chapter_limits_[chapter];if(begin==finish)continue;
        const auto a=chapter==start->chapter?start:at(begin,false),b=chapter==end->chapter?end:at(finish,true);
        if(a&&b)result.push_back({chapter,{a->anchor,b->anchor}});
    }return result;
}
}
