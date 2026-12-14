#if defined(NDEBUG)
#error "Substituted-font tests require active assertions"
#endif
#include "book/core/text_engine.h"
#include "book/core/text_itemizer.h"
#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <iostream>
using namespace bookcore::text;
static FontFace load(TextEngine& engine,const std::string& path) {
    std::ifstream file(path,std::ios::binary);assert(file);
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)),{});
    return engine.load_font(bytes);
}
int main(int argc,char** argv) {
    assert(argc==2);TextEngine engine;const std::string root=argv[1];
    auto encoded=load(engine,root+"/substituted-cjk.ttf");
    const bookcore::UnicodeRange only_space[]={{U' ',U' '}};
    const FontFace selection_faces[]={encoded.with_unicode_ranges(only_space),encoded};
    assert(font_for_cluster(selection_faces," ")==0);
    assert(font_for_cluster(selection_faces,"a\u0300")==1);
    ShapeRequest selection_request;selection_request.utf8="a\u0300";
    const auto selection_shape=shape_with_fallback(selection_faces,selection_request);
    assert(selection_shape.runs.size()==1 && selection_shape.runs.front().font_index==font_for_cluster(selection_faces,selection_request.utf8));
    assert(encoded.has_substituted_cjk());assert(encoded.layout_codepoint(0x08CE)!=0x08CE);
    const std::string source="科\u08ce\u0300\u05d0\u05d1\u1bad";
    ShapeRequest request;request.utf8=source;request.font_size=20;request.language="zh";request.direction=Direction::LeftToRight;
    const auto run=encoded.shape(request);assert(run.glyphs.size()==6);assert(run.source_size==source.size());
    for(const auto& g:run.glyphs) { assert(g.id!=0);assert(g.x_advance==20);assert(g.x_offset==0 && g.y_offset==0);assert(g.source_end>g.source_begin); }
    assert(run.x_advance==120);assert(run.glyphs[1].source_begin==3);assert(run.glyphs[1].source_end==6);
    const auto itemizer=TextItemizer::analyze(source);
    LineShapeRequest line;line.source_end=source.size();line.font_size=20;line.language="zh";
    const FontFace faces[]={encoded};const FontSelectionRun selected[]={{0,(uint32_t)source.size(),0}};
    for(const auto& shaped:{itemizer.shape_line(faces,line),itemizer.shape_line(faces,selected,line)}) {
        assert(shaped.x_advance==120);unsigned last=0;std::size_t count=0;
        for(const auto& r:shaped.visual_runs) {
            assert(!r.right_to_left());
            for(const auto& g:r.glyphs.glyphs) { assert(g.source_begin>=last);last=g.source_end;assert(g.x_advance==20);++count; }
        }
        assert(count==6 && last==source.size());
    }
    // Font-resolved analysis cannot leak into a neighboring ordinary font run.
    for(const auto name:{"ordinary-marks","sparse-substitution","opentype-marks"}) {
        auto ordinary=load(engine,root+"/"+name+".ttf");assert(!ordinary.has_substituted_cjk());assert(ordinary.layout_codepoint(0x0300)==0x0300);
        request.utf8="a\u0300";auto normal=ordinary.shape(request);
        assert(normal.glyphs.size()>=2);assert(normal.glyphs.back().x_advance==0);
        const FontFace mixed[]={encoded,ordinary};
        const FontSelectionRun only_normal[]={{0,(uint32_t)source.size(),1}};
        auto rtl=itemizer.shape_line(mixed,only_normal,line);
        bool found=false;for(const auto& r:rtl.visual_runs) found|=r.right_to_left();assert(found);
    }
    // A generated CC0 32px OpenType bitmap strike must still shape at the requested
    // logical size, including a cached-size revisit after querying metrics.
    auto bitmap=load(engine,root+"/fixed-strike.ttf");
    for(float size:{20.f,30.f,32.f,20.f}) {
        ShapeRequest fixed;fixed.utf8="a ";fixed.font_size=size;fixed.direction=Direction::LeftToRight;
        const auto shaped=bitmap.shape(fixed);
        assert(std::abs(shaped.x_advance-size*2)<.1f);
        (void)bitmap.metrics(size);
        assert(std::abs(bitmap.shape(fixed).x_advance-size*2)<.1f);
    }
    std::cout<<"Substituted CJK font scope, spacing, bidi, source anchors and normal marks passed\n";
}
