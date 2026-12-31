#include "resources.h"

#include "book/core/embedded_image.h"
#include "book/core/epub_publication.h"
#include "book/core/font_obfuscation.h"

#include <plutovg.h>
#include <unzip.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace reader_render {
namespace {
namespace fs = std::filesystem;
using bookcore::html::Box;
using bookcore::svg::Raster;
using namespace std::string_view_literals;

constexpr std::size_t mib = 1024 * 1024;
constexpr std::size_t max_path = 4096;
constexpr std::size_t max_entries = 16384;

bool valid_key(std::string_view key) {
    if (key.empty() || key.size() > max_path || key.front() == '/' ||
        key.find_first_of(":\\\0"sv) != std::string_view::npos) return false;
    while (!key.empty()) {
        const auto slash = key.find('/');
        const auto part = key.substr(0, slash);
        if (part.empty() || part == "." || part == "..") return false;
        if (slash == std::string_view::npos) break;
        key.remove_prefix(slash + 1);
    }
    return true;
}

std::string extension(const fs::path& path) {
    auto ext = path.extension().string();
    for (auto& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return ext;
}

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decode only the URI reference. The OPF parser and previous resolve calls
// already returned decoded keys, including literal '%' in resource names.
std::string resolve_key(std::string_view ref, std::string_view base) {
    ref = ref.substr(0, ref.find_first_of("?#"));
    if (ref.empty() || ref.size() > max_path || !valid_key(base)) return {};
    std::string path;
    for (std::size_t i = 0; i < ref.size(); ++i) {
        if (ref[i] != '%') path += ref[i];
        else {
            if (i + 2 >= ref.size()) return {};
            const int high = hex(ref[i + 1]), low = hex(ref[i + 2]);
            if (high < 0 || low < 0) return {};
            path += static_cast<char>(high * 16 + low);
            i += 2;
        }
    }
    if (path.front() == '/' || path.find_first_of(":\\\0"sv) != std::string::npos) return {};
    const auto key = (fs::path(base).parent_path() / path).lexically_normal().generic_string();
    return valid_key(key) ? key : std::string{};
}

// Read the central directory once. No entry is extracted to the filesystem.
class Archive {
    struct Entry {
        unz64_file_pos position;
        std::uint64_t size;
    };
    std::unique_ptr<std::remove_pointer_t<unzFile>, decltype(&unzClose)> zip{nullptr, unzClose};
    std::map<std::string, Entry, std::less<>> entries;

public:
    explicit Archive(const fs::path& path) {
        if (fs::file_size(path) > 512 * mib) throw std::runtime_error("EPUB exceeds 512 MiB");
        zip.reset(unzOpen64(path.string().c_str()));
        unz_global_info64 info{};
        if (!zip || unzGetGlobalInfo64(zip.get(), &info) != UNZ_OK ||
            !info.number_entry || info.number_entry > max_entries)
            throw std::runtime_error("Invalid or oversized EPUB ZIP directory");
        std::size_t names = 0;
        std::uint64_t expanded = 0;
        for (std::size_t i = 0; i < info.number_entry; ++i) {
            unz_file_info64 item{};
            unz64_file_pos pos{};
            std::array<char, max_path + 1> buffer{};
            if ((i ? unzGoToNextFile(zip.get()) : unzGoToFirstFile(zip.get())) != UNZ_OK ||
                unzGetCurrentFileInfo64(zip.get(), &item, buffer.data(), buffer.size(),
                                       nullptr, 0, nullptr, 0) != UNZ_OK ||
                unzGetFilePos64(zip.get(), &pos) != UNZ_OK || item.size_filename > max_path ||
                (names += item.size_filename) > 4 * mib ||
                item.uncompressed_size > 1024 * mib - expanded)
                throw std::runtime_error("Invalid or oversized EPUB entry");
            expanded += item.uncompressed_size;
            const std::string name(buffer.data(), item.size_filename);
            if (!valid_key(name)) throw std::runtime_error("Unsafe EPUB resource path");
            if (name.back() == '/') continue;
            if ((item.flag & 1) || (item.compression_method != 0 && item.compression_method != Z_DEFLATED))
                throw std::runtime_error("Encrypted or unsupported ZIP entry: " + name);
            if (!entries.emplace(name, Entry{pos, item.uncompressed_size}).second)
                throw std::runtime_error("Duplicate EPUB resource: " + name);
        }
    }

    std::optional<std::uint64_t> size(std::string_view key) const {
        const auto it = entries.find(key);
        if (it == entries.end()) return std::nullopt;
        return it->second.size;
    }

    void load(const std::string& key, std::string& bytes) {
        if (unzGoToFilePos64(zip.get(), &entries.at(key).position) != UNZ_OK ||
            unzOpenCurrentFile(zip.get()) != UNZ_OK)
            throw std::runtime_error("Cannot open EPUB resource: " + key);
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = unzReadCurrentFile(zip.get(), bytes.data() + offset,
                static_cast<unsigned>(bytes.size() - offset));
            if (count <= 0) break;
            offset += static_cast<std::size_t>(count);
        }
        if (unzCloseCurrentFile(zip.get()) != UNZ_OK || offset != bytes.size())
            throw std::runtime_error("Truncated EPUB resource or CRC mismatch: " + key);
    }
};

std::uint32_t big_endian(std::string_view data) {
    std::uint32_t value = 0;
    for (const unsigned char c : data) value = value * 256 + c;
    return value;
}

// Inspect dimensions before PlutoVG allocates its RGBA decode and ARGB surface.
Box dimensions(std::uint32_t w, std::uint32_t h) {
    if (!w || !h || w > 8192 || h > 8192 || w * h > 12 * mib)
        throw std::runtime_error("Image dimensions exceed the rendering budget");
    return {0, 0, static_cast<float>(w), static_cast<float>(h)};
}

// A drawing may carry its pictures itself.
bool embedded(std::string_view key) { return key.starts_with("data:image/"); }
bool drawing(std::string_view key) { return key.starts_with("data:image/svg") || extension(key) == ".svg"; }

Box bitmap_size(std::string_view data) {
    if (data.size() >= 33 && data.starts_with("\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR"sv))
        return dimensions(big_endian(data.substr(16, 4)), big_endian(data.substr(20, 4)));
    if (data.size() >= 10 && (data.starts_with("GIF87a"sv) || data.starts_with("GIF89a"sv))) {
        const unsigned w = static_cast<unsigned char>(data[6]) |
                           (static_cast<unsigned char>(data[7]) << 8);
        const unsigned h = static_cast<unsigned char>(data[8]) |
                           (static_cast<unsigned char>(data[9]) << 8);
        return dimensions(w, h);
    }
    if (!data.starts_with("\xff\xd8"sv)) return {};
    data.remove_prefix(2);
    while (data.size() >= 4 && data.front() == '\xff') {
        data.remove_prefix(1);
        if (data.front() == '\xff') continue;
        const unsigned char marker = data.front();
        const auto length = big_endian(data.substr(1, 2));
        if (length < 2 || length >= data.size() || marker == 0xda || marker == 0xd9) return {};
        if (marker >= 0xc0 && marker <= 0xc2 && length >= 8)
            return dimensions(big_endian(data.substr(6, 2)), big_endian(data.substr(4, 2)));
        data.remove_prefix(length + 1);
    }
    return {};
}

// PlutoVG's PNG decoder grows an intermediate buffer until the DEFLATE stream
// ends. A forged small IHDR must not let a large stream bypass the pixel cap.
bool bounded_png(std::string_view bytes, const Box& size) {
    bytes.remove_prefix(8);
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) throw std::runtime_error("PNG inflater initialization failed");
    const auto end = std::unique_ptr<z_stream, decltype(&inflateEnd)>(&stream, inflateEnd);
    std::array<unsigned char, 16384> scratch{};
    // At most 16 bits per RGBA channel plus a filter byte per Adam7 pass row.
    const auto budget = std::size_t(size.height) * (8 * std::size_t(size.width) + 7);
    bool complete = false;
    while (bytes.size() >= 12) {
        const auto length = big_endian(bytes.substr(0, 4));
        if (length > bytes.size() - 12) return false;
        const auto type = bytes.substr(4, 4);
        if (type == "IEND") return complete;
        if (type == "IDAT") {
            stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data() + 8));
            stream.avail_in = length;
            while (stream.avail_in > 0) {
                if (complete) return false;
                stream.next_out = scratch.data();
                stream.avail_out = scratch.size();
                const int status = inflate(&stream, Z_NO_FLUSH);
                if (stream.total_out > budget) throw std::runtime_error("PNG exceeds declared dimensions");
                if (status == Z_STREAM_END) complete = true;
                else if (status != Z_OK) return false;
            }
        }
        bytes.remove_prefix(length + 12);
    }
    return false;
}

Raster bitmap(const std::string& bytes, const Box& size) {
    if (bytes[0] == '\x89' && !bounded_png(bytes, size)) return {};
    using Surface = std::unique_ptr<plutovg_surface_t, decltype(&plutovg_surface_destroy)>;
    Surface surface(plutovg_surface_load_from_image_data(bytes.data(), static_cast<int>(bytes.size())),
                    plutovg_surface_destroy);
    if (!surface) return {};
    const int w = plutovg_surface_get_width(surface.get()), h = plutovg_surface_get_height(surface.get());
    if (w != size.width || h != size.height) return {};
    Raster result{w, h, std::vector<std::uint32_t>(std::size_t(w) * h)};
    const auto* data = plutovg_surface_get_data(surface.get());
    for (int y = 0; y < h; ++y)
        std::memcpy(result.pixels.data() + y * w, data + y * plutovg_surface_get_stride(surface.get()),
                    std::size_t(w) * 4);
    return result;
}
} // namespace

struct Resources::Impl final : bookcore::ResourceProvider {
    fs::path root;
    std::unique_ptr<Archive> archive;
    std::string source;
    std::string language;
    bookcore::PageProgression progression = bookcore::PageProgression::LeftToRight;
    std::vector<bookcore::epub::EncryptedFontResource> embedded_fonts;
    std::optional<bookcore::epub::Publication> publication;
    std::mutex mutex;
    std::size_t remaining = 512 * mib;

    Impl(const fs::path& input, std::size_t spine_index, bool read_navigation) {
        const auto path = fs::canonical(input);
        if (fs::is_directory(path)) root = path;
        else if (!fs::is_regular_file(path)) throw std::runtime_error("Expected a file or EPUB directory");
        else if (extension(path) == ".epub") archive = std::make_unique<Archive>(path);
        else {
            const auto ext = extension(path);
            if (ext != ".html" && ext != ".htm" && ext != ".xhtml")
                throw std::runtime_error("Expected an EPUB, XHTML or HTML file");
            if (spine_index) throw std::runtime_error("Standalone HTML only has spine index 0");
            if (read_navigation) throw std::invalid_argument("--navigation requires an EPUB");
            root = path.parent_path();
            source = path.filename().string();
        }
        if (source.empty()) {
            publication = bookcore::epub::open_publication(
                *this, "META-INF/container.xml", {}, {.read_navigation = read_navigation});
            const auto& book = *publication;
            if (spine_index >= book.spine.size()) throw std::runtime_error("EPUB spine index out of range");
            source = spine_resource(spine_index).href;
            language = book.metadata.language;
            progression = book.page_progression;
            embedded_fonts = bookcore::epub::read_encrypted_font_resources(*this);
        }
        if (!describe(source)) throw std::runtime_error("Missing source document: " + source);
    }

    const bookcore::epub::ManifestItem& spine_resource(std::size_t index) const {
        const auto& book = publication.value();
        const auto& item = book.spine.at(index);
        const auto fixed = uses_fixed_page(item);
        const auto fallback = bookcore::epub::resolve_manifest_fallback(
            book, item.idref, [fixed](const bookcore::epub::ManifestItem& entry) {
                if (fixed) return bookcore::epub::fixed_document_type(entry.media_type).has_value();
                return entry.media_type == "application/xhtml+xml" || entry.media_type == "text/html";
            });
        if (!fallback.manifest_index) throw std::runtime_error(fixed ?
            "Spine item has no supported fixed rendition" : "Spine item has no supported HTML rendition");
        return book.manifest[*fallback.manifest_index];
    }

    struct Location {
        fs::path file; // Empty for archive entries.
        std::uint64_t size;
    };

    std::optional<Location> locate(std::string_view key) const {
        if (!valid_key(key)) return std::nullopt;
        if (archive) {
            const auto bytes = archive->size(key);
            if (!bytes) return std::nullopt;
            return Location{{}, *bytes};
        }
        std::error_code ec;
        const auto path = fs::canonical(root / key, ec);
        if (ec || !valid_key(path.lexically_relative(root).generic_string()) ||
            !fs::is_regular_file(path, ec)) return std::nullopt;
        return Location{path, fs::file_size(path)};
    }

    std::optional<bookcore::ResourceInfo> describe(std::string_view key) const override {
        const auto info = locate(key);
        if (!info) return std::nullopt;
        return bookcore::ResourceInfo{{std::string(key), {}}, bookcore::ResourceType::Unknown, info->size, false};
    }

    std::optional<std::string> load(const std::string& key) {
        const auto info = locate(key);
        if (!info) return std::nullopt;
        const auto limit = extension(key) == ".css" ? 2 * mib : 16 * mib;
        std::lock_guard lock(mutex);
        if (info->size > limit || info->size > remaining)
            throw std::runtime_error("Resource exceeds the rendering budget: " + key);
        remaining -= info->size;
        std::string bytes(static_cast<std::size_t>(info->size), '\0');
        if (archive) archive->load(key, bytes);
        else {
            std::ifstream file(info->file, std::ios::binary);
            if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
                throw std::runtime_error("Cannot read resource: " + key);
        }
        return bytes;
    }

    bool read(std::string_view key, const bookcore::ResourceReadCallback& callback) override {
        const auto bytes = load(std::string(key));
        return bytes && callback({reinterpret_cast<const std::uint8_t*>(bytes->data()), bytes->size()});
    }
};

Resources::Resources(const fs::path& input, std::size_t spine_index, bool read_navigation)
    : impl_(std::make_shared<Impl>(input, spine_index, read_navigation)) {}

std::string Resources::source_path() const { return impl_->source; }
std::string Resources::language() const { return impl_->language; }
bookcore::PageProgression Resources::progression() const { return impl_->progression; }
const bookcore::epub::Publication* Resources::publication() const {
    return impl_->publication ? &*impl_->publication : nullptr;
}
std::optional<bookcore::epub::MediaOverlay> Resources::media_overlay(std::size_t index) const {
    if (!impl_->publication) throw std::invalid_argument("--media-overlay requires an EPUB");
    return bookcore::epub::read_media_overlay(*impl_, *impl_->publication, index);
}
const bookcore::epub::ManifestItem& Resources::spine_resource(std::size_t index) const {
    return impl_->spine_resource(index);
}

std::string Resources::resolve(const std::string& reference, const std::string& base) const {
    if (embedded(reference)) return reference;
    return resolve_key(reference, base.empty() ? impl_->source : base);
}

std::string Resources::read(const std::string& key) const {
    if (embedded(key)) return bookcore::html::data_url_bytes(key).value_or(std::string{});
    auto data = impl_->load(key);
    return data ? std::move(*data) : std::string{};
}

std::vector<std::uint8_t> Resources::read_font(const std::string& key) const {
    const auto data = read(key);
    std::vector<std::uint8_t> bytes(data.begin(), data.end());
    for (const auto& item : impl_->embedded_fonts) {
        if (item.href == key) {
            bookcore::fonts::transform_obfuscated_font(bytes, item.algorithm, item.identifier);
            break;
        }
    }
    return bytes;
}

Box Resources::image_size(const std::string& key) const {
    const auto bytes = read(key);
    if (bytes.empty()) return {};
    if (!drawing(key)) return bitmap_size(bytes);
    const auto size = bookcore::svg::size(bytes);
    return {0, 0, size.width, size.height};
}

Raster Resources::raster(const std::string& key, int width, int height,
                         const bookcore::svg::FontLoader& fonts, bookcore::svg::Size viewport) const {
    std::size_t calls = 0;
    const auto render = [&](auto&& self, const std::string& path, int depth) -> Raster {
        if (path.empty()) return {};
        if (depth > 4 || ++calls > 64) throw std::runtime_error("Nested image budget exceeded");
        const auto bytes = read(path);
        if (bytes.empty()) return {};
        if (!drawing(path)) {
            const auto size = bitmap_size(bytes);
            if (!size.width) return {};
            if (depth && (size.width > 2048 || size.height > 2048))
                throw std::runtime_error("SVG embedded bitmap too large");
            return bitmap(bytes, size);
        }
        int w = width, h = height;
        if (depth || w <= 0 || h <= 0) {
            const auto size = bookcore::svg::size(bytes);
            w = static_cast<int>(std::clamp(std::ceil(size.width), 1.f, 2048.f));
            h = static_cast<int>(std::clamp(std::ceil(size.height), 1.f, 2048.f));
        }
        return bookcore::svg::render(bytes, w, h, [&](const std::string& href) {
            return self(self, resolve(href, path), depth + 1);
        }, fonts, depth ? bookcore::svg::Size{} : viewport);
    };
    return render(render, key, 0);
}

} // namespace reader_render
