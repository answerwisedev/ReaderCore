#include "book/core/reader.h"
#include "book/core/html_scene_cache.h"
#include "epub_xml.h"
#include <array>
#include <unordered_map>

namespace bookcore::reader {
SpineResource resolve(const epub::Publication& book, const epub::SpineItem& item) {
    // The package reader already joined the original item with its manifest.
    // Avoid indexing the whole manifest again for every ordinary chapter.
    if (item.media_type == "application/xhtml+xml" || item.media_type == "text/html" ||
        item.media_type == "image/svg+xml")
        return {item.href,item.media_type,epub::ManifestFallbackStatus::Resolved,epub::is_fixed(item)};
    const auto r = epub::resolve_manifest_fallback(book, item.idref, [&](const auto& candidate) {
        return (candidate.id == item.idref && candidate.media_type == "image/svg+xml") ||
               candidate.media_type == "application/xhtml+xml" || candidate.media_type == "text/html";
    });
    const auto* target = r.manifest_index ? &book.manifest[*r.manifest_index] : nullptr;
    return {target ? target->href : item.href, target ? target->media_type : item.media_type,
            r.status, epub::is_fixed(item)};
}

epub::Publication open(ResourceProvider& resources, bool navigation) {
    auto load = [&](bool toc) {
        epub::PublicationOpenOptions options;
        options.read_navigation = toc;
        return epub::open_publication(resources, "META-INF/container.xml", {}, options);
    };
    if (!navigation) return load(false);
    epub::Publication book;
    try { book = load(true); }
    catch (const epub::PublicationError&) { book = load(false); }
    std::unordered_map<std::string,std::string> paths;
    for (const auto& item : book.spine) {
        auto effective = resolve(book,item);
        if (item.href != effective.href) paths.emplace(item.href,effective.href);
    }
    auto normalize = [&](auto& self, std::vector<epub::NavigationNode>& nodes) -> void {
        for (auto& node : nodes) {
            self(self,node.children);
            if (!node.target) continue;
            const auto found = paths.find(node.target->resource);
            // Non-spine references may lead to notes. Keep metadata and
            // headings intact, remapping only a resolved spine fallback.
            if (found != paths.end() && found->second != node.target->resource) {
                // Keep the original escaped fragment, including literal %23.
                auto suffix = node.href ? node.href->substr(node.target->resource.size()) : std::string{};
                node.target->resource = found->second;
                node.href = found->second + suffix;
            }
        }
    };
    if (!paths.empty()) normalize(normalize,book.table_of_contents);
    return book;
}

std::vector<Cue> chapter_audio(ResourceProvider& provider, const epub::Publication& book, size_t chapter,
                               std::unique_ptr<epub::OverlayTimeline>* timeline) {
    if (timeline) timeline->reset();
    const auto overlay = epub::read_media_overlay(provider, book, chapter);
    if (!overlay) return {};
    const auto& href = book.spine.at(chapter).href;
    const epub::PublicationLimits limits;
    const auto source = epub::xml::read_resource(provider, href, limits.maximum_fixed_document_bytes);
    const epub::xml::XmlDocument doc(source, limits);
    std::unordered_map<std::string, size_t> targets;
    auto scan = [&](auto& self, size_t index) -> void {
        auto id = doc.attribute(index, "id");
        if (id.empty()) id = doc.attribute(index, "xml:id");
        if (!id.empty()) targets.emplace(id,index);
        for (auto child : doc.node(index).children) self(self, child);
    };
    scan(scan,0);
    std::unordered_map<size_t, std::string> labels;
    std::vector<Cue> result;
    epub::MediaOverlay playable;
    size_t bytes = 0;
    for (const auto& cue : overlay->cues) {
        if (!cue.audio || cue.text.resource != href || !cue.audio->end ||
            cue.audio->begin.count() < 0 || *cue.audio->end <= cue.audio->begin) continue;
        std::string label;
        if (auto it = targets.find(cue.text.fragment); it != targets.end()) {
            auto [cached, fresh] = labels.try_emplace(it->second);
            if (fresh) {
                try { cached->second = doc.text_content(it->second,2048); }
                catch (const epub::PublicationError&) { /* Long targets remain playable by ID. */ }
            }
            label = cached->second;
        }
        bytes += label.size() + cue.audio->resource.size() + cue.text.fragment.size();
        if (result.size() >= 5000 || bytes > 1024*1024) break;
        result.push_back({cue.audio->resource, cue.text.fragment, std::move(label),
                          cue.audio->begin, *cue.audio->end, {}});
        auto& step = playable.cues.emplace_back();
        step.text = cue.text;
        step.audio = cue.audio;
    }
    if (!result.empty()) {
        playable.groups.emplace_back().last = result.size();
        try {
            auto clock = std::make_unique<epub::OverlayTimeline>(playable);
            for (const auto& step : clock->steps()) result.at(step.cue).elapsed = step.start.value();
            if (timeline) *timeline = std::move(clock);
        } catch (const std::overflow_error&) {
            throw epub::PublicationError("Chapter audio duration exceeds the clock range");
        }
    }
    return result;
}

Page fixed_page(const std::string& source, const std::string& href, float width, float height,
                html::Platform& platform, const Options& options) {
    Page page;
    page.diagnostics.fixed = true;
    auto& scene = page.scene;
    epub::FixedFonts fonts{options.fonts, options.font_supply, false, {}, {}, {}, {width, height}};
    scene = epub::layout_fixed_page(source,href,options.fixed_media,platform,options.language,{},{},fonts);
    auto& diag = page.diagnostics;
    diag.needs_fonts = fonts.needs_fonts;
    diag.font_error = std::move(fonts.font_error);
    diag.pending_fonts = std::move(fonts.pending);
    diag.missing_fonts = std::move(fonts.missing);
    for (const auto& warning : scene.warnings) diag.items.push_back(html::classify_warning(warning));
    epub::SpineView view;
    view.fixed = true;
    view.pages.emplace_back();
    const std::array<epub::FixedViewport,1> author{{{scene.width,scene.height}}};
    const auto fit = epub::compose_fixed_view(view,{width,height},author).front();
    if (!options.project_fixed) { page.placement = fit; return page; }
    const auto k = fit.scale;
    const auto x = [&](float v){ return fit.destination.x + k*v; };
    const auto y = [&](float v){ return fit.destination.y + k*v; };
    const auto box = [&](html::Box& b){ b = {x(b.x),y(b.y),k*b.width,k*b.height}; };
    for (auto& a:scene.anchors) box(a.bounds);
    for (auto& l:scene.links) box(l.bounds);
    for (auto& m:scene.media_regions) box(m.bounds);
    for (auto& r:scene.horizontal_scroll_regions) { box(r.viewport); r.content_width*=k; }
    for (auto& f:scene.fonts) { f.size*=k; f.letter_spacing*=k; }
    for (auto& c:scene.commands) {
        box(c.box);
        c.text_x=x(c.text_x); c.text_baseline=y(c.text_baseline); c.text_offset_x*=k;
        c.stroke_width*=k; c.blur_radius*=k;
        for (auto& d:c.dashes) d*=k;
        for (size_t i=0; i<c.path.size();) {
            const auto op=c.path[i++];
            const size_t n=op==3 ? 0 : op==2 ? 6 : 2;
            if (n>c.path.size()-i) throw std::runtime_error("Invalid fixed-page path");
            for(size_t j=0;j<n;j+=2) { c.path[i]=x(c.path[i]); c.path[i+1]=y(c.path[i+1]); i+=2; }
        }
        if (c.gradient) {
            auto g=std::make_shared<html::Gradient>(*c.gradient);
            const size_t n=c.kind==html::CommandKind::ConicGradient ? 2 : 4;
            for (size_t i=0;i<n;++i) g->geometry[i]*=k;
            c.gradient=std::move(g);
        }
        if (c.shaped_text) {
            auto t=std::make_shared<html::ShapedText>(*c.shaped_text);
            t->font_size*=k; t->x_advance*=k; t->y_advance*=k;
            for(auto& r:t->runs) for(auto& g:r.glyphs) {
                g.x*=k; g.y*=k; g.x_advance*=k; g.y_advance*=k;
            }
            c.shaped_text=std::move(t);
        }
    }
    scene.width=width; scene.height=height;
    scene.fragmentation_breaks={{0,html::FragmentationRule::Allow},{height,html::FragmentationRule::Allow}};
    html::rebind_scene_fonts(scene,platform);
    return page;
}
}
