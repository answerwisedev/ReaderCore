#pragma once
#include "book/core/epub_fixed.h"
#include "book/core/epub_media_overlay.h"
#include "book/core/html_layout.h"

namespace bookcore::reader {
// Computed declarations on visible elements, never a scan of raw CSS strings.
struct Features {
    bool vertical_rl=false, vertical_lr=false, math=false, columns=false;
    // Vertical text and formulae place glyphs and need font faces.
    bool needs_faces() const { return vertical_rl || vertical_lr || math; }
};
struct Diagnostics {
    Features requested;
    // A pre-paginated page: one immutable canvas, never cut into pages.
    bool fixed=false;
    // Fonts for this chapter are not available yet. The scene is
    // provisional: display it, but do not confirm, cache or checkpoint it;
    // lay out again once fonts arrive. The preview callback is not called.
    bool needs_fonts=false;
    // Set when a font callback failed (a resolver threw). Implies needs_fonts.
    std::string font_error;
    // Glyphs drawn as missing: confirmed coverage gaps.
    std::size_t missing_glyphs=0;
    // Structured form of the fields above and of the scene's warnings.
    // Content that cannot be laid out as styled is shown as plain text,
    // links and images, and reported here.
    std::vector<html::LayoutDiagnostic> items;
    // Union of the font supply's pending and confirmed-missing scalars.
    std::vector<UnicodeRange> pending_fonts, missing_fonts;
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
    // One uninterrupted surface for scrolling, instead of pages that each
    // fill `height`. Vertical text still comes as such pages, one below the
    // other, because hosts scroll downwards.
    bool continuous=false;
    // The scene contains decoded DOM text for script-dependent font fallback.
    // Without faces the platform measures and draws horizontal text itself.
    // A UnsupportedLayout thrown here is reported as a font supply failure
    // (Diagnostics::font_error).
    std::function<html::FontCascade(uint32_t,const html::Scene&)> fonts;
    // Preferred over fonts when set: reports pending and missing coverage.
    std::function<html::FontSupply(uint32_t,const html::Scene&)> font_supply;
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
