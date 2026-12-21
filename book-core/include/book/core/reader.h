#pragma once
#include "book/core/epub_fixed.h"
#include "book/core/epub_media_overlay.h"
#include "book/core/html_layout.h"

namespace bookcore::reader {
// Computed declarations on visible elements, never a scan of raw CSS strings.
struct Features {
    bool vertical_rl=false, vertical_lr=false, math=false, columns=false;
    bool requires_flow() const { return vertical_rl || vertical_lr || math; }
};
enum class Engine { Rich, Flow, Fixed };
struct Diagnostics {
    Features requested;
    Engine engine=Engine::Rich;
    std::string fallback;
    bool needs_fonts=false;
};
struct Page {
    html::Scene scene;
    Diagnostics diagnostics;
    std::optional<epub::FixedPlacement> placement;
};
struct Options {
    std::string styles, language, fixed_media;
    // Set for hosts that cache a viewport-space display list.
    bool project_fixed=false;
    // The scene contains decoded DOM text for script-dependent font fallback.
    std::function<html::FlowFonts(uint32_t,const html::Scene&)> fonts;
    float top=0, bottom=0;
    std::function<void(const html::Scene&)> preview;
    html::LayoutStageCallback stage;
};
Page layout(const std::string& source,const std::string& href,float width,float height,
            html::Platform& platform,const Options& options={});
// Normalise navigation against the readable spine. A malformed optional TOC
// must not prevent the host from opening an otherwise valid package.
epub::Publication open(ResourceProvider&, bool navigation = true);

struct SpineResource {
    std::string href, media;
    epub::ManifestFallbackStatus status;
    bool fixed=false;
};
SpineResource resolve(const epub::Publication&, const epub::SpineItem&);
struct Cue {
    std::string audio, fragment, label;
    epub::MediaTime begin, end, elapsed;
};
// Only locally bound recordings, in SMIL order. Invalid optional overlays
// are reported through PublicationError; reading the chapter stays independent.
std::vector<Cue> chapter_audio(ResourceProvider&,const epub::Publication&,size_t chapter,
                               std::unique_ptr<epub::OverlayTimeline>* timeline = nullptr);
}
