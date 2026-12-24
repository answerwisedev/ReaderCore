#pragma once
// Structured layout diagnostics (M1 diagnostic contract).
//
// Every rejection, provisional result and degraded style is reported
// with a stable code, how it was handled, what it concerns and, when known,
// the UTF-8 byte range in the chapter source. Hosts match codes, never the
// message text. Numeric values are shared with the C interface.

#include <cstdint>
#include <string>
#include <vector>

namespace bookcore::html {

enum class DiagnosticCode : std::uint32_t {
    Unsupported = 1,          // An element could not be laid out as styled: its
                              // text, links and images are shown plainly.
    FontsPending = 3,         // Required fonts are not available yet.
    FontSupplyFailed = 4,     // The font callback failed.
    FontsMissing = 5,         // Glyphs are drawn as missing.
    StyleIgnored = 6,         // A computed style was not applied.
    StyleApproximated = 7,    // A computed style was drawn approximately.
    ResourceUnavailable = 8,  // A referenced resource could not be used.
    LimitReached = 9,         // A drawing budget truncated output.
};

enum class DiagnosticHandling : std::uint32_t {
    Rejected = 1,      // No result for this request.
    Provisional = 3,   // Display only: do not confirm, cache or checkpoint.
    Substituted = 4,   // Fallback fonts or placeholders were used.
    Ignored = 5,       // Not applied.
    Approximated = 6,  // Applied approximately or partially.
};

struct LayoutDiagnostic {
    DiagnosticCode code = DiagnosticCode::StyleApproximated;
    DiagnosticHandling handling = DiagnosticHandling::Approximated;
    // CSS property, element name, capability or resource; may be empty.
    std::string subject;
    // English detail for logs. Not stable; do not parse.
    std::string message;
    // UTF-8 byte range in the chapter source; {0, 0} when unknown.
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    // Code-specific count (missing glyphs), otherwise 0.
    std::uint32_t count = 0;
    bool operator==(const LayoutDiagnostic&) const = default;
};

// Structured form of one Scene::warnings entry.
LayoutDiagnostic classify_warning(const std::string& warning);

} // namespace bookcore::html
