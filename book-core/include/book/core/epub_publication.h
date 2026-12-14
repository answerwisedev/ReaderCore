#pragma once

#include "book/core/book_core.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace bookcore::epub {

/** Hard limits applied before untrusted publication metadata is retained. */
struct PublicationLimits {
    std::size_t maximum_container_bytes = 1024 * 1024;
    std::size_t maximum_package_bytes = 4 * 1024 * 1024;
    std::size_t maximum_navigation_bytes = 8 * 1024 * 1024;
    std::size_t maximum_xml_nodes = 100'000;
    std::size_t maximum_xml_depth = 64;
    std::size_t maximum_attributes_per_node = 256;
    std::size_t maximum_title_bytes = 16 * 1024;
};

struct PublicationOpenOptions {
    /** Keep normal book-open latency independent of a potentially large TOC. */
    bool read_navigation = true;
};

/**
 * Optional package metadata replacements. A missing field is left byte-for-byte
 * untouched; an engaged empty vector removes every direct element of that kind.
 */
struct PublicationMetadataEdit {
    std::optional<std::vector<std::string>> titles;
    std::optional<std::vector<std::string>> authors;
    std::optional<std::vector<std::string>> publishers;
    std::optional<std::vector<std::string>> descriptions;
};

struct ManifestItem {
    std::string id;
    std::string href;
    std::string media_type;
    std::vector<std::string> properties;
    /** Manifest IDs, retained without prematurely choosing a platform fallback. */
    std::optional<std::string> fallback_id;
    std::optional<std::string> media_overlay_id;
};

struct SpineItem {
    std::string idref;
    std::string href;
    std::string media_type;
    std::vector<std::string> properties;
    bool linear = true;
};

struct NavigationNode {
    std::string title;
    std::optional<std::string> href;
    std::vector<NavigationNode> children;
};

enum class ManifestFallbackStatus {
    Resolved,
    Unsupported,
    MissingTarget,
    Cycle,
};

struct ManifestFallbackResolution {
    ManifestFallbackStatus status = ManifestFallbackStatus::Unsupported;
    /** Present only for Resolved; indexes Publication::manifest. */
    std::optional<std::size_t> manifest_index;
    /** Every visited manifest index, including the starting resource. */
    std::vector<std::size_t> chain;
};

using ManifestItemSupport = std::function<bool(const ManifestItem&)>;

/**
 * Immutable package metadata. Resource hrefs are normalized, decoded,
 * book-root-relative paths. Navigation fragments remain appended after '#'.
 */
struct Publication {
    BookMetadata metadata;
    /** Ordered package metadata values; BookMetadata contains their first values. */
    std::vector<std::string> titles;
    std::vector<std::string> languages;
    std::vector<std::string> authors;
    std::vector<std::string> publishers;
    std::vector<std::string> subjects;
    std::vector<std::string> descriptions;
    std::string package_href;
    PageProgression page_progression = PageProgression::LeftToRight;
    std::vector<ManifestItem> manifest;
    std::vector<SpineItem> spine;
    /** EPUB 3 cover-image, EPUB 2 meta cover, or guide cover, in that order. */
    std::optional<std::string> cover_href;
    /** EPUB 3 Navigation Document or EPUB 2 NCX actually used for this TOC. */
    std::optional<std::string> navigation_href;
    std::vector<NavigationNode> table_of_contents;
};

class PublicationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct EncryptedFontResource {
    std::string href;
    std::string algorithm;
    std::string identifier;
};

/** Reads bounded OCF encryption metadata. Unsupported algorithms remain explicit;
 * callers must reject them rather than attempting to load encrypted bytes. */
[[nodiscard]] std::vector<EncryptedFontResource> read_encrypted_font_resources(
    ResourceProvider& resources, const PublicationLimits& limits = {});

/**
 * Opens an EPUB package through the platform-neutral ResourceProvider.
 *
 * Only container.xml, the package document and at most one EPUB 3 Navigation
 * Document plus one EPUB 2 NCX fallback are read. Spine XHTML, CSS, images and
 * fonts remain lazy. No path may escape the logical publication root.
 */
[[nodiscard]] Publication open_publication(
    ResourceProvider& resources,
    std::string_view container_href = "META-INF/container.xml",
    const PublicationLimits& limits = {},
    const PublicationOpenOptions& options = {});

/**
 * Rewrites only selected direct children of the OPF metadata element.
 *
 * Existing element tags and attributes are retained whenever possible. The
 * manifest, spine, guide, custom metadata and every unedited source range are
 * copied verbatim. The returned package is parsed again by callers before it is
 * committed to storage.
 */
[[nodiscard]] std::string rewrite_package_metadata(
    std::string_view package_source,
    const PublicationMetadataEdit& edit,
    const PublicationLimits& limits = {});

/**
 * Applies EPUB's manifest fallback chain without embedding renderer policy in
 * the package parser. Missing targets and cycles are reported, not hidden.
 */
[[nodiscard]] ManifestFallbackResolution resolve_manifest_fallback(
    const Publication& publication,
    std::string_view manifest_id,
    const ManifestItemSupport& supports);

}  // namespace bookcore::epub
