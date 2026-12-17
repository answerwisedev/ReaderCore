#include "book/core/html_scene_cache.h"
#include "book/core/html_reading.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html {
namespace {

constexpr std::size_t max_cache_bytes = 256U * 1024U * 1024U;
constexpr std::size_t max_string_bytes = 16U * 1024U * 1024U;
constexpr std::uint32_t max_commands = detail::scene_command_limit;
constexpr std::uint32_t max_fonts = 65536;
constexpr std::uint32_t max_font_faces = 4096;
constexpr std::uint32_t max_sources = 4096;
constexpr std::uint32_t max_paths = 16U * 1024U * 1024U;
constexpr std::uint32_t max_glyphs = 16U * 1024U * 1024U;
constexpr std::uint32_t max_runs = 1048576;
constexpr std::uint32_t max_misc = 65536;
constexpr std::uint32_t max_text_nodes = 1000000;
constexpr std::uint32_t max_anchors = 65536;
constexpr std::uint32_t max_links = 131072;
constexpr std::uint32_t max_media_regions = 4096;
constexpr std::uint32_t max_media_sources_per_region = 32;
constexpr std::uint32_t max_media_sources = 16384;
constexpr std::array<std::uint8_t, 8> magic{'B', 'K', 'S', 'C', 'E', 'N', 'E', 0};

template<class To, class From>
To bit_copy(const From& value) {
    static_assert(sizeof(To) == sizeof(From));
    static_assert(std::is_trivially_copyable_v<To> && std::is_trivially_copyable_v<From>);
    To result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

class Writer {
public:
    std::vector<std::uint8_t> out;

    void raw(const void* data, std::size_t size) {
        if (size > max_cache_bytes || out.size() > max_cache_bytes - size)
            throw std::length_error("HTML scene cache exceeds 256 MiB");
        if (size == 0) return;
        // All inputs are independent scalar arrays, strings or the separately
        // owned payload. One checked resize/copy avoids iterator/range-insert
        // bookkeeping for the many short fields in a glyph-heavy scene.
        const auto offset = out.size();
        out.resize(offset + size);
        std::memcpy(out.data() + offset, data, size);
    }
    void u8(std::uint8_t value) {
        if (out.size() >= max_cache_bytes)
            throw std::length_error("HTML scene cache exceeds 256 MiB");
        out.push_back(value);
    }
    // Append each scalar once instead of performing 2/4/8 vector inserts and
    // bounds checks. Explicit little-endian encoding makes the wire format
    // independent of host endian, alignment or struct padding.
    template<class UInt>
    void little_endian(UInt value) {
        static_assert(std::is_unsigned_v<UInt>);
        std::array<std::uint8_t, sizeof(UInt)> bytes;
        for (std::size_t i = 0; i < bytes.size(); ++i)
            bytes[i] = static_cast<std::uint8_t>(value >> (i * 8));
        raw(bytes.data(), bytes.size());
    }
    void u16(std::uint16_t value) { little_endian(value); }
    void u32(std::uint32_t value) { little_endian(value); }
    void u64(std::uint64_t value) { little_endian(value); }
    void i32(std::int32_t value) { u32(bit_copy<std::uint32_t>(value)); }
    void f32(float value) {
        if (!std::isfinite(value)) throw std::invalid_argument("Non-finite HTML scene value");
        u32(bit_copy<std::uint32_t>(value));
    }
    void boolean(bool value) { u8(value ? 1 : 0); }
    void string(const std::string& value) {
        if (value.size() > max_string_bytes) throw std::length_error("HTML scene string exceeds limit");
        u32(static_cast<std::uint32_t>(value.size()));
        raw(value.data(), value.size());
    }
    void count(std::size_t value, std::uint32_t limit) {
        if (value > limit) throw std::length_error("HTML scene collection exceeds limit");
        u32(static_cast<std::uint32_t>(value));
    }
};

class Reader {
    std::span<const std::uint8_t> input;
    std::size_t offset = 0;
public:
    explicit Reader(std::span<const std::uint8_t> bytes) : input(bytes) {}
    std::span<const std::uint8_t> raw(std::size_t size) {
        if (size > input.size() - std::min(offset, input.size()))
            throw std::invalid_argument("Truncated HTML scene cache");
        auto result = input.subspan(offset, size);
        offset += size;
        return result;
    }
    std::uint8_t u8() { return raw(1).front(); }
    std::uint16_t u16() {
        const auto data = raw(2);
        return static_cast<std::uint16_t>(data[0]) |
               static_cast<std::uint16_t>(data[1] << 8);
    }
    std::uint32_t u32() {
        const auto data = raw(4);
        std::uint32_t result = 0;
        for (unsigned index = 0; index < 4; ++index)
            result |= std::uint32_t(data[index]) << (index * 8);
        return result;
    }
    std::uint64_t u64() {
        const auto data = raw(8);
        std::uint64_t result = 0;
        for (unsigned index = 0; index < 8; ++index)
            result |= std::uint64_t(data[index]) << (index * 8);
        return result;
    }
    std::int32_t i32() { const auto value = u32(); return bit_copy<std::int32_t>(value); }
    float f32() {
        const auto value = u32();
        const auto result = bit_copy<float>(value);
        if (!std::isfinite(result)) throw std::invalid_argument("Non-finite HTML scene cache value");
        return result;
    }
    bool boolean() {
        const auto value = u8();
        if (value > 1) throw std::invalid_argument("Invalid HTML scene boolean");
        return value != 0;
    }
    std::string string(std::uint32_t limit = max_string_bytes) {
        const auto size = count(limit);
        const auto bytes = raw(size);
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
    std::uint32_t count(std::uint32_t limit) {
        const auto value = u32();
        if (value > limit) throw std::invalid_argument("HTML scene collection exceeds limit");
        return value;
    }
    bool done() const { return offset == input.size(); }
    std::size_t remaining() const { return input.size() - offset; }
};

std::uint64_t checksum(std::span<const std::uint8_t> bytes) {
    std::uint64_t value = 14695981039346656037ULL;
    for (const auto byte : bytes) {
        value ^= byte;
        value *= 1099511628211ULL;
    }
    return value;
}

void write_box(Writer& writer, const Box& value) {
    writer.f32(value.x); writer.f32(value.y);
    writer.f32(value.width); writer.f32(value.height);
}
Box read_box(Reader& reader) {
    return {reader.f32(), reader.f32(), reader.f32(), reader.f32()};
}
void write_strings(Writer& writer, const std::vector<std::string>& values,
                   std::uint32_t limit = max_misc) {
    writer.count(values.size(), limit);
    for (const auto& value : values) writer.string(value);
}
std::vector<std::string> read_strings(Reader& reader, std::uint32_t limit = max_misc) {
    std::vector<std::string> result;
    const auto count = reader.count(limit);
    result.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) result.push_back(reader.string());
    return result;
}
void write_floats(Writer& writer, const std::vector<float>& values,
                  std::uint32_t limit = max_paths) {
    writer.count(values.size(), limit);
    for (const auto value : values) writer.f32(value);
}
std::vector<float> read_floats(Reader& reader, std::uint32_t limit = max_paths) {
    std::vector<float> result;
    const auto count = reader.count(limit);
    result.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) result.push_back(reader.f32());
    return result;
}

void write_font_face(Writer& writer, const FontFace& face) {
    if (!valid_unicode_ranges(face.unicode_ranges)) throw std::invalid_argument("Invalid font Unicode ranges");
    writer.string(face.family); writer.i32(face.weight); writer.boolean(face.italic);
    writer.count(face.sources.size(), max_sources);
    for (const auto& source : face.sources) {
        writer.string(source.value); writer.boolean(source.local);
    }
    writer.count(face.unicode_ranges.size(), 256);
    for (const auto& range : face.unicode_ranges) { writer.u32(range.first); writer.u32(range.last); }
}
FontFace read_font_face(Reader& reader) {
    FontFace face;
    face.family = reader.string(); face.weight = reader.i32(); face.italic = reader.boolean();
    const auto count = reader.count(max_sources);
    face.sources.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
        face.sources.push_back({reader.string(), reader.boolean()});
    const auto range_count = reader.count(256);
    face.unicode_ranges.clear();
    for (std::uint32_t index = 0; index < range_count; ++index)
        face.unicode_ranges.push_back({reader.u32(), reader.u32()});
    if (!valid_unicode_ranges(face.unicode_ranges)) throw std::invalid_argument("Invalid cached font Unicode ranges");
    return face;
}
void write_font(Writer& writer, const FontDefinition& font) {
    if (font.id == 0 || font.size <= 0 || font.weight < 1 || font.weight > 1000 ||
        !std::isfinite(font.oblique_angle) || font.oblique_angle < -90 || font.oblique_angle > 90 ||
        (!font.oblique && font.oblique_angle != 0) || !valid_synthesis(font.synthesis))
        throw std::invalid_argument("Invalid HTML scene font definition");
    writer.u32(font.id); write_strings(writer, font.families, 1024);
    writer.f32(font.size); writer.i32(font.weight); writer.boolean(font.italic);
    writer.i32(font.decoration); writer.f32(font.letter_spacing);
    writer.boolean(font.oblique); writer.f32(font.oblique_angle);
    writer.u8(font.synthesis);
    writer.count(font.features.size(), 1024);
    for (const auto& feature : font.features) {
        const auto valid_tag = [&] {
            for (int shift : {24, 16, 8, 0}) {
                const auto byte = (feature.tag >> shift) & 0xffU;
                if (byte < 0x20 || byte > 0x7e) return false;
            }
            return true;
        };
        if (!valid_tag()) throw std::invalid_argument("Invalid HTML font feature tag");
        writer.u32(feature.tag); writer.u32(feature.value);
    }
}
FontDefinition read_font(Reader& reader) {
    FontDefinition font;
    font.id = reader.u32(); font.families = read_strings(reader, 1024);
    font.size = reader.f32(); font.weight = reader.i32(); font.italic = reader.boolean();
    font.decoration = reader.i32(); font.letter_spacing = reader.f32();
    font.oblique = reader.boolean(); font.oblique_angle = reader.f32();
    font.synthesis = reader.u8();
    const auto feature_count = reader.count(1024);
    font.features.reserve(feature_count);
    for (std::uint32_t index = 0; index < feature_count; ++index) {
        FontFeature feature{reader.u32(), reader.u32()};
        for (int shift : {24, 16, 8, 0}) {
            const auto byte = (feature.tag >> shift) & 0xffU;
            if (byte < 0x20 || byte > 0x7e)
                throw std::invalid_argument("Invalid HTML font feature tag");
        }
        font.features.push_back(feature);
    }
    if (font.id == 0 || font.size <= 0 || font.weight < 1 || font.weight > 1000 ||
        font.oblique_angle < -90 || font.oblique_angle > 90 || (!font.oblique && font.oblique_angle != 0) ||
        !valid_synthesis(font.synthesis))
        throw std::invalid_argument("Invalid HTML scene font definition");
    return font;
}

void write_glyph_font(Writer& writer, const GlyphFont& font) {
    writer.string(font.source); writer.u32(font.collection_index);
    writer.u16(font.weight); writer.boolean(font.italic);
    writer.count(font.axes.size(), 256);
    for (const auto& axis : font.axes) { writer.u32(axis.tag); writer.f32(axis.value); }
}
GlyphFont read_glyph_font(Reader& reader) {
    GlyphFont font;
    font.source = reader.string(); font.collection_index = reader.u32();
    font.weight = reader.u16(); font.italic = reader.boolean();
    if (font.weight < 1 || font.weight > 1000)
        throw std::invalid_argument("Invalid glyph font weight");
    const auto count = reader.count(256);
    font.axes.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index)
        font.axes.push_back({reader.u32(), reader.f32()});
    return font;
}
void write_shaped(Writer& writer, const std::shared_ptr<const ShapedText>& shaped) {
    writer.boolean(static_cast<bool>(shaped));
    if (!shaped) return;
    writer.f32(shaped->font_size); writer.f32(shaped->x_advance); writer.f32(shaped->y_advance);
    writer.count(shaped->runs.size(), max_runs);
    std::size_t glyph_count = 0;
    for (const auto& run : shaped->runs) {
        write_glyph_font(writer, run.font);
        writer.u32(run.source_begin); writer.u32(run.source_end); writer.boolean(run.right_to_left);
        if (run.glyphs.size() > max_glyphs - std::min<std::size_t>(glyph_count, max_glyphs))
            throw std::length_error("HTML scene glyph count exceeds limit");
        glyph_count += run.glyphs.size();
        writer.count(run.glyphs.size(), max_glyphs);
        for (const auto& glyph : run.glyphs) {
            writer.u32(glyph.id); writer.u32(glyph.source_begin); writer.u32(glyph.source_end);
            writer.f32(glyph.x); writer.f32(glyph.y);
            writer.f32(glyph.x_advance); writer.f32(glyph.y_advance);
        }
    }
}
std::shared_ptr<const ShapedText> read_shaped(Reader& reader, std::size_t& total_glyphs) {
    if (!reader.boolean()) return {};
    auto shaped = std::make_shared<ShapedText>();
    shaped->font_size = reader.f32(); shaped->x_advance = reader.f32();
    shaped->y_advance = reader.f32();
    const auto run_count = reader.count(max_runs);
    shaped->runs.reserve(run_count);
    for (std::uint32_t run_index = 0; run_index < run_count; ++run_index) {
        PositionedGlyphRun run;
        run.font = read_glyph_font(reader);
        run.source_begin = reader.u32(); run.source_end = reader.u32();
        run.right_to_left = reader.boolean();
        const auto count = reader.count(max_glyphs);
        if (count > max_glyphs - std::min<std::size_t>(total_glyphs, max_glyphs))
            throw std::invalid_argument("HTML scene glyph count exceeds limit");
        total_glyphs += count;
        run.glyphs.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            PositionedGlyph glyph;
            glyph.id = reader.u32(); glyph.source_begin = reader.u32(); glyph.source_end = reader.u32();
            glyph.x = reader.f32(); glyph.y = reader.f32();
            glyph.x_advance = reader.f32(); glyph.y_advance = reader.f32();
            run.glyphs.push_back(glyph);
        }
        shaped->runs.push_back(std::move(run));
    }
    return shaped;
}

void validate_decoration_shadow(const Command& command) {
    if (command.kind != CommandKind::TextDecorationShadow) return;
    if (!(command.stroke_width > 0) || !std::isfinite(command.stroke_width) ||
        !std::isfinite(command.blur_radius) || command.blur_radius < 0 || command.blur_radius > 256 ||
        command.path.empty() || !command.text.empty() || command.text_node || command.shaped_text)
        throw std::invalid_argument("Invalid HTML text-decoration shadow");
}

bool has_text_scale(TextAxis axis) {
    return axis == TextAxis::VerticalCombined || axis == TextAxis::MathStretch;
}

void validate_text_scale(const Command& command) {
    if (!has_text_scale(command.text_axis)) {
        if (command.text_scale_x != 1)
            throw std::invalid_argument("Unexpected horizontal text scale");
        return;
    }
    const auto& text = command.shaped_text;
    const auto math = command.text_axis == TextAxis::MathStretch;
    if (!text || text->runs.empty() || command.text.empty() ||
        !std::isfinite(text->font_size) || !(text->font_size > 0) ||
        (!math && (command.box.width != text->font_size || command.box.height != text->font_size)) ||
        !std::isfinite(text->x_advance) || text->x_advance <= 0 ||
        !(command.text_scale_x > 0 && command.text_scale_x <= 1) ||
        text->x_advance * command.text_scale_x > std::nextafter(command.box.width, INFINITY))
        throw std::invalid_argument("Invalid scaled text command");
    if (math && (!(command.box.width > 0) || !(command.box.height > 0) || text->y_advance != 0 ||
        std::any_of(text->runs.begin(), text->runs.end(), [](const auto& run) {
            return run.glyphs.empty() || std::any_of(run.glyphs.begin(), run.glyphs.end(),
                [](const auto& glyph) { return glyph.y_advance != 0; });
        }))) throw std::invalid_argument("Invalid stretched math glyph");
}

void write_command(Writer& writer, const Command& command) {
    const auto kind = static_cast<std::uint32_t>(command.kind);
    if (kind > static_cast<std::uint32_t>(CommandKind::TextDecorationShadow))
        throw std::invalid_argument("Unknown HTML scene command");
    validate_decoration_shadow(command);
    const auto axis = static_cast<std::uint32_t>(command.text_axis);
    if (axis > static_cast<std::uint32_t>(TextAxis::MathStretch) ||
        (axis && command.kind != CommandKind::Text))
        throw std::invalid_argument("Invalid command text axis");
    validate_text_scale(command);
    // Version 31 reserves the high byte of the command tag for the text axis.
    writer.u32(kind | (axis << 24)); write_box(writer, command.box); write_box(writer, command.image_source);
    writer.u32(command.color); writer.u32(command.font); writer.string(command.text);
    writer.u32(command.text_node); writer.u32(command.source_begin); writer.u32(command.source_end);
    write_floats(writer, command.path); writer.f32(command.stroke_width);
    write_floats(writer, command.dashes, max_misc); writer.boolean(command.round_caps);
    writer.boolean(command.viewport_fixed);
    writer.boolean(static_cast<bool>(command.gradient));
    if (command.gradient) {
        for (const auto value : command.gradient->geometry) writer.f32(value);
        write_floats(writer, command.gradient->offsets, max_misc);
        writer.count(command.gradient->colors.size(), max_misc);
        for (const auto color : command.gradient->colors) writer.u32(color);
        writer.boolean(command.gradient->repeat);
    }
    writer.f32(command.blur_radius);
    writer.f32(command.text_offset_x);
	writer.f32(command.text_x);
	writer.f32(command.text_baseline);
	writer.u32(command.scroll_region);
	writer.u32(command.table_fragment_edge);
	writer.f32(command.table_fragment_edge_y);
    write_shaped(writer, command.shaped_text);
    if (has_text_scale(command.text_axis)) writer.f32(command.text_scale_x);
}
Command read_command(Reader& reader, std::size_t& glyph_count) {
    const auto tag = reader.u32();
    const auto kind = tag & 0xffffffu;
    const auto axis = tag >> 24;
    if (axis > static_cast<std::uint32_t>(TextAxis::MathStretch) ||
        (axis && kind != static_cast<std::uint32_t>(CommandKind::Text)))
        throw std::invalid_argument("Invalid cached text axis");
    if (kind > static_cast<std::uint32_t>(CommandKind::TextDecorationShadow))
        throw std::invalid_argument("Unknown HTML scene command");
    Command command{};
    command.kind = static_cast<CommandKind>(kind);
    command.text_axis = static_cast<TextAxis>(axis);
    command.box = read_box(reader); command.image_source = read_box(reader);
    command.color = reader.u32(); command.font = reader.u32(); command.text = reader.string();
    command.text_node = reader.u32(); command.source_begin = reader.u32(); command.source_end = reader.u32();
    command.path = read_floats(reader); command.stroke_width = reader.f32();
    command.dashes = read_floats(reader, max_misc); command.round_caps = reader.boolean();
    command.viewport_fixed = reader.boolean();
    if (reader.boolean()) {
        auto gradient = std::make_shared<Gradient>();
        for (auto& value : gradient->geometry) value = reader.f32();
        gradient->offsets = read_floats(reader, max_misc);
        const auto count = reader.count(max_misc);
        gradient->colors.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) gradient->colors.push_back(reader.u32());
        gradient->repeat = reader.boolean();
        if (gradient->offsets.size() != gradient->colors.size())
            throw std::invalid_argument("Gradient stop arrays differ in size");
        command.gradient = std::move(gradient);
    }
    command.blur_radius = reader.f32();
    command.text_offset_x = reader.f32();
    command.text_x = reader.f32();
	command.text_baseline = reader.f32();
	command.scroll_region = reader.u32();
	command.table_fragment_edge = reader.u32();
	command.table_fragment_edge_y = reader.f32();
    command.shaped_text = read_shaped(reader, glyph_count);
    if (has_text_scale(command.text_axis)) command.text_scale_x = reader.f32();
    validate_text_scale(command);
    validate_decoration_shadow(command);
    return command;
}

void validate_fragmentation_breaks(const Scene& scene) {
	if (scene.fragmentation_breaks.size() < 2 ||
		scene.fragmentation_breaks.front().y != 0 ||
		std::abs(scene.fragmentation_breaks.back().y - scene.height) >= .01f ||
		!std::is_sorted(scene.fragmentation_breaks.begin(), scene.fragmentation_breaks.end(),
			[](const auto& left, const auto& right) { return left.y < right.y; }) ||
		std::adjacent_find(scene.fragmentation_breaks.begin(), scene.fragmentation_breaks.end(),
			[](const auto& left, const auto& right) { return right.y - left.y < .01f; }) !=
			scene.fragmentation_breaks.end() ||
		std::any_of(scene.fragmentation_breaks.begin(), scene.fragmentation_breaks.end(),
			[&](const auto& value) { return !std::isfinite(value.y) || value.y < 0 ||
				value.y > scene.height || value.rule > FragmentationRule::Prohibit ||
				value.page_side > FragmentationPageSide::Verso ||
				(value.rule != FragmentationRule::Force &&
					value.page_side != FragmentationPageSide::Any); }))
		throw std::invalid_argument("Invalid HTML fragmentation boundaries");
}

void write_fragmentation_breaks(Writer& writer, const Scene& scene) {
	writer.count(scene.fragmentation_breaks.size(), max_commands);
	for (const auto& boundary : scene.fragmentation_breaks) {
		writer.f32(boundary.y);
		writer.u8(static_cast<std::uint8_t>(boundary.rule));
		writer.u8(static_cast<std::uint8_t>(boundary.page_side));
	}
}

std::vector<FragmentationBoundary> read_fragmentation_breaks(Reader& reader) {
	const auto count = reader.count(max_commands);
	std::vector<FragmentationBoundary> result;
	result.reserve(count);
	for (std::uint32_t index = 0; index < count; ++index)
		result.push_back({reader.f32(), static_cast<FragmentationRule>(reader.u8()),
			static_cast<FragmentationPageSide>(reader.u8())});
	return result;
}

// Track origins, accumulated page offsets and extents have independent
// float rounding. Compare sums in double with a small bound relative to
// the edge's precision, including far down a tall chapter.
bool within_edge(float start, float length, float edge) {
    const auto ulp = double(edge) - std::nextafter(edge, 0.f);
    return double(start) + length <= double(edge) + 4 * ulp;
}

void validate_flow_fragments(const Scene& scene) {
    const FlowFragment* previous = nullptr;
    int direction = 0;
    for (const auto& f : scene.flow_fragments) {
        if (f.column >= 64 || scene.fragmentation_breaks.size() < 2 ||
            f.page >= scene.fragmentation_breaks.size() - 1 ||
            f.command_begin >= f.command_end || f.command_end > scene.commands.size() ||
            (previous && (previous->command_end > f.command_begin || previous->page > f.page ||
                          (previous->page == f.page && previous->column >= f.column))))
            throw std::invalid_argument("Invalid Flow fragment order or command range");
        const auto& b = f.bounds;
        if (!std::isfinite(b.x) || !std::isfinite(b.y) || !std::isfinite(b.width) ||
            !std::isfinite(b.height) || !std::isfinite(f.used) ||
            b.x < 0 || b.y < scene.fragmentation_breaks[f.page].y ||
            b.width <= 0 || b.height <= 0 || f.used <= 0 ||
            !within_edge(b.x, b.width, scene.width) ||
            !within_edge(b.y, b.height, scene.fragmentation_breaks[f.page + 1].y) ||
            !within_edge(0, f.used, f.vertical ? b.width : b.height))
            throw std::invalid_argument("Invalid Flow fragment extent");

        // In reading order the tracks advance monotonically on the inline
        // axis. Permit decreasing positions for RTL and gaps after projection.
        if (!previous || previous->page != f.page) direction = 0;
        else {
            const auto& a = previous->bounds;
            const auto start = f.vertical ? a.y : a.x;
            const auto next = f.vertical ? b.y : b.x;
            const int step = next > start ? 1 : -1;
            const auto span = step > 0 ? (f.vertical ? a.height : a.width) :
                                       (f.vertical ? b.height : b.width);
            if (f.vertical != previous->vertical || (direction && direction != step) || start == next ||
                !within_edge(std::min(start, next), span, std::max(start, next)))
                throw std::invalid_argument("Overlapping or unordered Flow tracks");
            direction = step;
        }
        previous = &f;
    }
}

void write_flow_fragments(Writer& writer, const Scene& scene) {
    validate_flow_fragments(scene);
    writer.count(scene.flow_fragments.size(), max_commands);
    for (const auto& f : scene.flow_fragments) {
        writer.u32(f.page); writer.u32(f.column);
        writer.u32(f.command_begin); writer.u32(f.command_end);
        write_box(writer, f.bounds);
        writer.f32(f.used); writer.boolean(f.vertical);
    }
}

void read_flow_fragments(Reader& reader, Scene& scene) {
    // Non-empty, disjoint ranges give us a bound before allocation.
    const auto count = reader.count(static_cast<std::uint32_t>(scene.commands.size()));
    scene.flow_fragments.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
        scene.flow_fragments.push_back({reader.u32(), reader.u32(), reader.u32(), reader.u32(),
                                        read_box(reader), reader.f32(), reader.boolean()});
    validate_flow_fragments(scene);
}

constexpr std::uint32_t max_math_nodes = 131072, max_expression_nodes = 4096;
constexpr std::uint32_t max_math_string = 65536;

// Formula coordinates accumulate local baseline shifts and a page origin.
// Bound rounding relative to that coordinate scale, never a device pixel.
bool math_contains(float start, float extent, float child, float span) {
    const auto magnitude = std::max({std::abs(start), extent, std::abs(child), span});
    const auto tolerance = double(magnitude) * std::numeric_limits<float>::epsilon() * 8;
    return double(start) <= double(child) + tolerance &&
           double(child) + span <= double(start) + extent + tolerance;
}

struct MathValidation {
    const std::vector<Command>& commands;
    const std::unordered_map<std::uint32_t, std::string_view>& sources;
    const std::vector<MathBox>& nodes;
    std::size_t next = 0, bytes = 0;
    std::uint32_t last_source = 0, last_end = 0;

    void token(const MathBox& node) {
        std::size_t length = 0;
        for (auto i = node.command_begin; i < node.command_end; ++i) {
            const auto& c = commands[i];
            const auto it = sources.find(c.text_node);
            if (c.kind != CommandKind::Text || !c.text_node || it == sources.end() ||
                c.source_begin >= c.source_end || c.source_end > it->second.size() ||
                c.text_node < last_source || (c.text_node == last_source && c.source_begin < last_end) ||
                c.text != it->second.substr(c.source_begin, c.source_end - c.source_begin))
                throw std::invalid_argument("Invalid MathML token source");
            last_source = c.text_node;
            last_end = c.source_end;
            length += c.text.size();
            bytes += c.text.size();
            if (length > 16 * 1024 || bytes > 256 * 1024)
                throw std::invalid_argument("Excessive MathML text");
        }
    }

    // Consume one complete preorder subtree. Decorating ink belongs to its
    // parent only. Children partition every remaining command exactly once.
    std::size_t subtree(std::size_t parent, unsigned depth) {
        if (depth >= 64) throw std::invalid_argument("Excessive MathML tree depth");
        const auto& node = nodes[next++];
        const auto me = next; // one-based
        const auto role = node.role;
        if (node.parent != parent || role > MathRole::MatrixCell ||
            (role == MathRole::Formula) != (parent == 0) || node.id.size() > max_math_string ||
            node.command_begin >= node.command_end || node.command_end > commands.size())
            throw std::invalid_argument("Invalid MathML role, parent or command range");
        const auto& b = node.bounds;
        if (!std::isfinite(b.x) || !std::isfinite(b.y) || !std::isfinite(b.width) ||
            !std::isfinite(b.height) || !std::isfinite(b.x + b.width) || !std::isfinite(b.y + b.height) ||
            !std::isfinite(node.baseline) || b.height <= 0 || b.width < 0 || (!parent && b.width == 0) ||
            !math_contains(b.y, b.height, node.baseline, 0))
            throw std::invalid_argument("Invalid MathML box or baseline");
        if (parent) {
            const auto& box = nodes[parent - 1].bounds;
            if (!math_contains(box.x, box.width, b.x, b.width) ||
                !math_contains(box.y, box.height, b.y, b.height))
                throw std::invalid_argument("MathML child outside parent");
        }
        if (role == MathRole::Identifier || role == MathRole::Number ||
            role == MathRole::Operator || role == MathRole::Text) {
            token(node);
            return 0;
        }
        auto cursor = node.command_begin;
        const auto decoration = [&](CommandKind kind, std::string_view text) {
            if (cursor >= node.command_end) throw std::invalid_argument("Missing MathML decoration");
            const auto& command = commands[cursor++];
            if (command.kind != kind || command.text != text || command.text_node ||
                command.source_begin || command.source_end)
                throw std::invalid_argument("Invalid MathML decoration");
        };
        const auto radical = role == MathRole::Root || role == MathRole::SquareRoot;
        if (radical && commands[cursor].kind == CommandKind::FillPath) {
            const auto& c = commands[cursor];
            decoration(CommandKind::FillPath, "");
            if (c.shaped_text || c.stroke_width || c.path.size() < 10 || c.path.size() > 64 ||
                c.path.size() % 3 != 1 || c.path.back() != 3 || !(c.box.width > 0 && c.box.height > 0) ||
                !math_contains(b.x, b.width, c.box.x, c.box.width) ||
                !math_contains(b.y, b.height, c.box.y, c.box.height))
                throw std::invalid_argument("Invalid MathML radical outline");
            for (std::size_t i = 0; i + 2 < c.path.size(); i += 3)
                if (c.path[i] != (i ? 1 : 0) ||
                    !math_contains(c.box.x, c.box.width, c.path[i+1], 0) ||
                    !math_contains(c.box.y, c.box.height, c.path[i+2], 0))
                    throw std::invalid_argument("Invalid MathML radical vertex");
        } else if (radical) decoration(CommandKind::Text, "√");
        if (radical || role == MathRole::Fraction) decoration(CommandKind::Fill, "");
        std::size_t n = 0, columns = 0;
        while (next < nodes.size() && nodes[next].parent == me) {
            const auto& child = nodes[next];
            if (child.command_begin != cursor || child.command_end > node.command_end ||
                (role == MathRole::Matrix) != (child.role == MathRole::MatrixRow) ||
                (role == MathRole::MatrixRow) != (child.role == MathRole::MatrixCell))
                throw std::invalid_argument("Invalid MathML child or non-contiguous commands");
            cursor = child.command_end;
            const auto children = subtree(me, depth + 1);
            ++n;
            if ((role == MathRole::Matrix || role == MathRole::MatrixRow) && n > 64)
                throw std::invalid_argument("Oversized MathML matrix");
            if (role == MathRole::Matrix) {
                if ((columns && columns != children) || n * children > 1024)
                    throw std::invalid_argument("Invalid MathML matrix shape");
                columns = children;
            }
        }
        const bool binary = role == MathRole::Fraction || role == MathRole::Root ||
                            role == MathRole::Superscript || role == MathRole::Subscript;
        if (!n || cursor != node.command_end || (binary && n != 2) || (role == MathRole::SubSup && n != 3))
            throw std::invalid_argument("Invalid MathML operands or command coverage");
        return n;
    }
};

void validate_math(const Scene& scene) {
    if (scene.math.empty()) return;
    if (scene.math.size() > max_math_nodes / 2 || scene.math.size() > scene.commands.size())
        throw std::invalid_argument("Too many MathML expressions");
    std::unordered_map<std::uint32_t, std::string_view> sources;
    for (const auto& node : scene.text_nodes)
        if (!sources.emplace(node.id, node.text).second)
            throw std::invalid_argument("Ambiguous MathML source");
    auto fragment = scene.flow_fragments.begin();
    std::size_t count = 0;
    std::uint32_t end = 0;
    for (const auto& expression : scene.math) {
        const auto& nodes = expression.nodes;
        if (nodes.size() < 2 || nodes.size() > max_expression_nodes ||
            (count += nodes.size()) > max_math_nodes || expression.alt_text.size() > max_math_string ||
            !(expression.scale > 0 && expression.scale <= 1) ||
            nodes.front().command_begin < end)
            throw std::invalid_argument("Invalid or overlapping MathML expressions");
        MathValidation validation{scene.commands, sources, nodes};
        validation.subtree(0, 0);
        if (validation.next != nodes.size()) throw std::invalid_argument("Detached MathML subtree");
        end = nodes.front().command_end;
        if (!scene.flow_fragments.empty()) {
            const auto begin = nodes.front().command_begin;
            while (fragment != scene.flow_fragments.end() && fragment->command_end <= begin) ++fragment;
            if (fragment == scene.flow_fragments.end() ||
                fragment->command_begin > begin || fragment->command_end < end)
                throw std::invalid_argument("MathML expression outside its Flow fragment");
        }
    }
}

bool has_reading_order(const Scene& scene) {
    return scene.reading_order && !scene.reading_order->nodes.empty();
}

void write_math(Writer& writer, const Scene& scene) {
    // The optional v35 suffix precedes the v36 tree. An explicit zero math
    // count disambiguates a tree-only scene from a scene with formulas.
    if (scene.math.empty() && !has_reading_order(scene)) return;
    validate_math(scene);
    writer.count(scene.math.size(), max_math_nodes / 2);
    for (const auto& expression : scene.math) {
        writer.string(expression.alt_text);
        writer.boolean(expression.display);
        writer.boolean(expression.math_font);
        writer.f32(expression.scale);
        writer.count(expression.nodes.size(), max_expression_nodes);
        for (const auto& node : expression.nodes) {
            writer.u8(static_cast<std::uint8_t>(node.role));
            writer.u32(node.parent);
            writer.u32(node.command_begin);
            writer.u32(node.command_end);
            write_box(writer, node.bounds);
            writer.f32(node.baseline);
            writer.string(node.id);
        }
    }
}

void read_math(Reader& reader, Scene& scene) {
    if (reader.done()) return;
    const auto count = reader.count(std::min(max_math_nodes / 2, std::uint32_t(scene.commands.size())));
    if (!count && reader.done()) throw std::invalid_argument("Empty MathML cache extension");
    std::uint32_t remaining = max_math_nodes;
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& expression = scene.math.emplace_back();
        expression.alt_text = reader.string(max_math_string);
        expression.display = reader.boolean();
        expression.math_font = reader.boolean();
        expression.scale = reader.f32();
        const auto size = reader.count(std::min(max_expression_nodes, remaining));
        if (size < 2) throw std::invalid_argument("Incomplete MathML expression");
        remaining -= size;
        expression.nodes.reserve(size);
        for (std::uint32_t j = 0; j < size; ++j)
            expression.nodes.push_back({static_cast<MathRole>(reader.u8()), reader.u32(), reader.u32(),
                reader.u32(), read_box(reader), reader.f32(), reader.string(max_math_string)});
    }
    validate_math(scene);
}

void write_reading_order(Writer& writer, const Scene& scene) {
    if (!has_reading_order(scene)) return;
    const auto& order = *scene.reading_order;
    validate_reading_order(order, scene);
    writer.count(order.nodes.size(), max_reading_nodes);
    for (const auto& node : order.nodes) {
        static_assert(static_cast<unsigned>(ReadingRole::Text) < 64);
        writer.u8(static_cast<std::uint8_t>(node.role) | (node.block ? 0x80 : 0) |
                  (node.space_before ? 0x40 : 0));
        writer.u32(node.parent);
        writer.u32(node.level);
        writer.string(node.id);
        writer.string(node.language);
        writer.string(node.label);
        writer.string(node.href);
        if (node.role == ReadingRole::Text) {
            writer.u32(node.source.start.node);
            writer.u32(node.source.start.offset);
            writer.u32(node.source.end.node);
            writer.u32(node.source.end.offset);
        }
    }
}

void read_reading_order(Reader& reader, Scene& scene) {
    if (reader.done()) return;
    const auto count = reader.count(max_reading_nodes);
    // Check the fixed prefix and all four string lengths before reserving
    // storage. The Text-only offsets and string contents need additional bytes.
    constexpr std::size_t minimum_node_bytes = 1 + 2 * 4 + 4 * 4;
    if (!count || count > reader.remaining() / minimum_node_bytes)
        throw std::invalid_argument("Invalid HTML reading order size");
    auto order = std::make_shared<ReadingOrder>();
    order->nodes.reserve(count);
    std::uint32_t budget = max_reading_bytes;
    const auto field = [&](std::uint32_t limit) {
        auto text = reader.string(std::min(limit, budget));
        budget -= static_cast<std::uint32_t>(text.size());
        return text;
    };
    for (std::uint32_t i = 0; i < count; ++i) {
        auto& node = order->nodes.emplace_back();
        const auto flags = reader.u8();
        node.block = (flags & 0x80) != 0;
        node.space_before = (flags & 0x40) != 0;
        node.role = static_cast<ReadingRole>(flags & 0x3f);
        if (node.role > ReadingRole::Text)
            throw std::invalid_argument("Unknown HTML reading role");
        node.parent = reader.u32();
        node.level = reader.u32();
        node.id = field(max_reading_field);
        node.language = field(max_reading_language);
        node.label = field(max_reading_field);
        node.href = field(max_reading_field);
        if (node.role == ReadingRole::Text) {
            node.source.start = {reader.u32(), reader.u32()};
            node.source.end = {reader.u32(), reader.u32()};
        }
    }
    validate_reading_order(*order, scene);
    scene.reading_order = std::move(order);
}

void validate_table_fragmentation_contexts(const Scene& scene) {
	if (scene.table_fragmentation_contexts.size() > 4096)
		throw std::invalid_argument("Too many HTML table fragmentation contexts");
	std::size_t total_boundaries = 0;
	std::size_t total_edges = 0;
	for (std::size_t index = 0; index < scene.table_fragmentation_contexts.size(); ++index) {
		const auto& table = scene.table_fragmentation_contexts[index];
		const bool header_absent = table.header_top == 0 && table.header_bottom == 0;
		const bool footer_absent = table.footer_top == 0 && table.footer_bottom == 0;
		if (table.id != index + 1 || !std::isfinite(table.table_left) ||
			!std::isfinite(table.table_right) || table.table_right <= table.table_left ||
			!std::isfinite(table.table_top) ||
			!std::isfinite(table.table_bottom) || !std::isfinite(table.header_top) ||
			!std::isfinite(table.header_bottom) || !std::isfinite(table.footer_top) ||
			!std::isfinite(table.footer_bottom) || table.table_top < 0 ||
			table.table_bottom <= table.table_top || table.table_bottom > scene.height ||
			(!header_absent && (table.table_top > table.header_top ||
				table.header_top >= table.header_bottom ||
				table.header_bottom > table.table_bottom)) ||
			(!footer_absent && (table.footer_top <
					(header_absent ? table.table_top : table.header_bottom) ||
				table.footer_top >= table.footer_bottom ||
				table.footer_bottom > table.table_bottom)) ||
			table.continuation_boundaries.empty() ||
			table.continuation_boundaries.size() > 4096 ||
			!std::is_sorted(table.continuation_boundaries.begin(),
				table.continuation_boundaries.end()))
			throw std::invalid_argument("Invalid HTML table fragmentation context");
		if (total_boundaries > max_commands || table.continuation_boundaries.size() >
			max_commands - total_boundaries)
			throw std::invalid_argument("HTML table continuation boundary limit exceeded");
		total_boundaries += table.continuation_boundaries.size();
		const float start = header_absent ? table.table_top : table.header_bottom;
		const float end = footer_absent ? table.table_bottom : table.footer_top;
		for (std::size_t boundary_index = 0;
			boundary_index < table.continuation_boundaries.size(); ++boundary_index) {
			const auto value = table.continuation_boundaries[boundary_index];
			if (!std::isfinite(value) || value < start - .01f ||
				value >= end - .01f ||
				(boundary_index && value - table.continuation_boundaries[boundary_index - 1] < .01f))
				throw std::invalid_argument("Invalid HTML table continuation boundary");
			const auto found = std::lower_bound(scene.fragmentation_breaks.begin(),
				scene.fragmentation_breaks.end(), value - .01f,
				[](const FragmentationBoundary& boundary, float target) {
					return boundary.y < target;
				});
			if (found == scene.fragmentation_breaks.end() ||
				std::abs(found->y - value) >= .01f ||
				found->rule == FragmentationRule::Prohibit)
				throw std::invalid_argument("Table continuation is not a legal fragmentation boundary");
		}
		if (table.edges.size() > 4096 || total_edges > max_commands ||
			table.edges.size() > max_commands - total_edges)
			throw std::invalid_argument("HTML table fragment edge limit exceeded");
		total_edges += table.edges.size();
		const auto eligible = [&](float y) {
			const auto near = [y](float value) { return std::abs(value - y) < .01f; };
			if (near(table.table_top) || near(table.table_bottom) ||
				(!header_absent && (near(table.header_top) || near(table.header_bottom))) ||
				(!footer_absent && (near(table.footer_top) || near(table.footer_bottom)))) return true;
			return std::any_of(table.continuation_boundaries.begin(),
				table.continuation_boundaries.end(), near);
		};
		for (std::size_t edge_index = 0; edge_index < table.edges.size(); ++edge_index) {
			const auto& edge = table.edges[edge_index];
			if (!std::isfinite(edge.y) || !std::isfinite(edge.ink.x) ||
				!std::isfinite(edge.ink.y) || !std::isfinite(edge.ink.width) ||
				!std::isfinite(edge.ink.height) || !(edge.ink.width > 0) ||
				!(edge.ink.height > 0) || !eligible(edge.y) ||
				edge.ink.y > edge.y + .01f ||
				edge.ink.y + edge.ink.height < edge.y - .01f ||
				(edge_index && edge.y - table.edges[edge_index - 1].y < .01f))
				throw std::invalid_argument("Invalid HTML table fragment edge");
		}
	}
}

void validate_command_table_fragment_edges(const Scene& scene) {
	for (const auto& command : scene.commands) {
		if (!command.table_fragment_edge) {
			if (command.table_fragment_edge_y != 0)
				throw std::invalid_argument("Untagged HTML command has a table fragment edge y");
			continue;
		}
		if (command.table_fragment_edge > scene.table_fragmentation_contexts.size() ||
			!std::isfinite(command.table_fragment_edge_y))
			throw std::invalid_argument("HTML command refers to an unknown table fragment edge");
		const auto& table = scene.table_fragmentation_contexts[command.table_fragment_edge - 1];
		const auto found = std::lower_bound(table.edges.begin(), table.edges.end(),
			command.table_fragment_edge_y - .01f,
			[](const TableFragmentationContext::Edge& edge, float value) {
				return edge.y < value;
			});
		if (found == table.edges.end() ||
			std::abs(found->y - command.table_fragment_edge_y) >= .01f)
			throw std::invalid_argument("HTML command refers to an unregistered table fragment edge");
	}
}

void write_table_fragmentation_contexts(Writer& writer, const Scene& scene) {
	validate_table_fragmentation_contexts(scene);
	writer.count(scene.table_fragmentation_contexts.size(), 4096);
	for (const auto& table : scene.table_fragmentation_contexts) {
		writer.u32(table.id);
		writer.f32(table.table_left); writer.f32(table.table_right);
		writer.f32(table.table_top); writer.f32(table.table_bottom);
		writer.f32(table.header_top); writer.f32(table.header_bottom);
		writer.f32(table.footer_top); writer.f32(table.footer_bottom);
		write_floats(writer, table.continuation_boundaries, 4096);
		writer.count(table.edges.size(), 4096);
		for (const auto& edge : table.edges) {
			writer.f32(edge.y);
			write_box(writer, edge.ink);
		}
	}
}

std::vector<TableFragmentationContext> read_table_fragmentation_contexts(Reader& reader) {
	const auto count = reader.count(4096);
	std::vector<TableFragmentationContext> result;
	result.reserve(count);
	for (std::uint32_t index = 0; index < count; ++index) {
		TableFragmentationContext table;
		table.id = reader.u32();
		table.table_left = reader.f32(); table.table_right = reader.f32();
		table.table_top = reader.f32(); table.table_bottom = reader.f32();
		table.header_top = reader.f32(); table.header_bottom = reader.f32();
		table.footer_top = reader.f32(); table.footer_bottom = reader.f32();
		table.continuation_boundaries = read_floats(reader, 4096);
		const auto edge_count = reader.count(4096);
		table.edges.reserve(edge_count);
		for (std::uint32_t edge_index = 0; edge_index < edge_count; ++edge_index)
			table.edges.push_back({reader.f32(), read_box(reader)});
		result.push_back(std::move(table));
	}
	return result;
}

void validate_horizontal_scroll_regions(const Scene& scene) {
	if (scene.horizontal_scroll_regions.size() > 4096)
		throw std::invalid_argument("Too many horizontal scroll regions");
	for (std::size_t index = 0; index < scene.horizontal_scroll_regions.size(); ++index) {
		const auto& region = scene.horizontal_scroll_regions[index];
		const auto expected = static_cast<std::uint32_t>(index + 1);
		if (region.id != expected || region.parent >= region.id ||
			!std::isfinite(region.viewport.x) || !std::isfinite(region.viewport.y) ||
			!std::isfinite(region.viewport.width) || !std::isfinite(region.viewport.height) ||
			!(region.viewport.width > 0 && region.viewport.height > 0) ||
			!std::isfinite(region.content_width) ||
			region.content_width <= region.viewport.width + .5f)
			throw std::invalid_argument("Invalid horizontal scroll region");
	}
	for (const auto& command : scene.commands)
		if (command.scroll_region > scene.horizontal_scroll_regions.size())
			throw std::invalid_argument("HTML command refers to an unknown scroll region");
}

void write_horizontal_scroll_regions(Writer& writer, const Scene& scene) {
	validate_horizontal_scroll_regions(scene);
	writer.count(scene.horizontal_scroll_regions.size(), 4096);
	for (const auto& region : scene.horizontal_scroll_regions) {
		writer.u32(region.id);
		writer.u32(region.parent);
		write_box(writer, region.viewport);
		writer.f32(region.content_width);
	}
}

std::vector<HorizontalScrollRegion> read_horizontal_scroll_regions(Reader& reader) {
	const auto count = reader.count(4096);
	std::vector<HorizontalScrollRegion> result;
	result.reserve(count);
	for (std::uint32_t index = 0; index < count; ++index)
		result.push_back({reader.u32(), reader.u32(), read_box(reader), reader.f32()});
	return result;
}

std::vector<std::uint8_t> serialize_payload(const Scene& scene) {
    Writer writer;
    writer.f32(scene.width); writer.f32(scene.height);
	validate_fragmentation_breaks(scene);
	validate_table_fragmentation_contexts(scene);
	validate_command_table_fragment_edges(scene);
    writer.count(scene.font_faces.size(), max_font_faces);
    for (const auto& face : scene.font_faces) write_font_face(writer, face);
    writer.count(scene.fonts.size(), max_fonts);
    for (const auto& font : scene.fonts) write_font(writer, font);
    writer.count(scene.text_nodes.size(), max_text_nodes);
    for (const auto& node : scene.text_nodes) {
        if (node.id == 0 || node.html_source_begin > node.html_source_end)
            throw std::invalid_argument("Invalid HTML scene text node");
        writer.u32(node.id); writer.string(node.text);
        writer.u32(node.html_source_begin); writer.u32(node.html_source_end);
    }
    writer.count(scene.anchors.size(), max_anchors);
    std::unordered_set<std::string> anchor_ids;
    for (const auto& anchor : scene.anchors) {
        if (anchor.id.empty() || !anchor_ids.insert(anchor.id).second ||
            anchor.bounds.width < 0 || anchor.bounds.height < 0)
            throw std::invalid_argument("Invalid or duplicate HTML scene element anchor");
        writer.string(anchor.id); write_box(writer, anchor.bounds);
        writer.boolean(anchor.footnote); writer.string(anchor.footnote_text);
    }
    writer.count(scene.links.size(), max_links);
    for (const auto& link : scene.links) {
        if (link.href.empty() || link.bounds.width <= 0 || link.bounds.height <= 0 ||
			link.scroll_region > scene.horizontal_scroll_regions.size())
            throw std::invalid_argument("Invalid HTML scene link region");
        writer.string(link.href); write_box(writer, link.bounds); writer.boolean(link.footnote);
		writer.u32(link.scroll_region);
    }
	writer.count(scene.media_regions.size(), max_media_regions);
	std::size_t media_source_count = 0;
	for (const auto& media : scene.media_regions) {
		if (media.source.empty() || media.bounds.width <= 0 || media.bounds.height <= 0 ||
			media.scroll_region > scene.horizontal_scroll_regions.size() ||
			(media.kind != MediaKind::Audio && media.kind != MediaKind::Video) ||
			media.source.size() > 64U * 1024U || media.media_type.size() > 4096U ||
			media.alternative_sources.size() >= max_media_sources_per_region)
			throw std::invalid_argument("Invalid HTML scene media region");
		media_source_count += 1 + media.alternative_sources.size();
		if (media_source_count > max_media_sources)
			throw std::invalid_argument("HTML scene media source count exceeds budget");
		writer.string(media.source);
		writer.string(media.media_type);
		writer.count(media.alternative_sources.size(), max_media_sources_per_region - 1);
		for (const auto& alternative : media.alternative_sources) {
			if (alternative.source.empty() || alternative.source.size() > 64U * 1024U ||
				alternative.media_type.size() > 4096U)
				throw std::invalid_argument("Invalid HTML scene media source");
			writer.string(alternative.source);
			writer.string(alternative.media_type);
		}
		write_box(writer, media.bounds);
		writer.u8(static_cast<std::uint8_t>(media.kind));
		writer.boolean(media.controls);
		writer.boolean(media.autoplay);
		writer.boolean(media.loop);
		writer.boolean(media.muted);
		writer.u32(media.scroll_region);
	}
	write_horizontal_scroll_regions(writer, scene);
    writer.count(scene.commands.size(), max_commands);
    for (const auto& command : scene.commands) write_command(writer, command);
	write_fragmentation_breaks(writer, scene);
	write_table_fragmentation_contexts(writer, scene);
    write_strings(writer, scene.warnings);
    writer.count(scene.svgs.size(), max_misc);
    for (const auto& svg : scene.svgs) {
        writer.string(svg.key); writer.string(svg.source); writer.string(svg.base);
    }
    writer.boolean(scene.footnotes_in_flow);
    write_flow_fragments(writer, scene);
    write_math(writer, scene);
    write_reading_order(writer, scene);
    return std::move(writer.out);
}

Scene deserialize_payload(std::span<const std::uint8_t> bytes) {
    Reader reader(bytes);
    Scene scene;
    scene.width = reader.f32(); scene.height = reader.f32();
    if (scene.width <= 0 || scene.height <= 0)
        throw std::invalid_argument("Invalid HTML scene dimensions");
    const auto face_count = reader.count(max_font_faces);
    scene.font_faces.reserve(face_count);
    for (std::uint32_t index = 0; index < face_count; ++index)
        scene.font_faces.push_back(read_font_face(reader));
    const auto font_count = reader.count(max_fonts);
    scene.fonts.reserve(font_count);
    std::unordered_set<std::uint32_t> font_ids;
    for (std::uint32_t index = 0; index < font_count; ++index) {
        auto font = read_font(reader);
        if (!font_ids.insert(font.id).second)
            throw std::invalid_argument("Duplicate HTML scene font id");
        scene.fonts.push_back(std::move(font));
    }
    const auto text_node_count = reader.count(max_text_nodes);
    scene.text_nodes.reserve(text_node_count);
    std::unordered_map<std::uint32_t, std::size_t> text_node_sizes;
    for (std::uint32_t index = 0; index < text_node_count; ++index) {
        TextNode node;
        node.id = reader.u32(); node.text = reader.string();
        node.html_source_begin = reader.u32(); node.html_source_end = reader.u32();
        if (node.id == 0 || node.html_source_begin > node.html_source_end ||
            !text_node_sizes.emplace(node.id, node.text.size()).second)
            throw std::invalid_argument("Invalid or duplicate HTML scene text node");
        scene.text_nodes.push_back(std::move(node));
    }
    const auto anchor_count = reader.count(max_anchors);
    scene.anchors.reserve(anchor_count);
    std::unordered_set<std::string> anchor_ids;
    for (std::uint32_t index = 0; index < anchor_count; ++index) {
        ElementAnchor anchor{reader.string(), read_box(reader), reader.boolean(), reader.string()};
        if (anchor.id.empty() || !anchor_ids.insert(anchor.id).second ||
            anchor.bounds.width < 0 || anchor.bounds.height < 0 ||
            (!anchor.footnote && !anchor.footnote_text.empty()))
            throw std::invalid_argument("Invalid or duplicate HTML scene element anchor");
        scene.anchors.push_back(std::move(anchor));
    }
    const auto link_count = reader.count(max_links);
    scene.links.reserve(link_count);
    for (std::uint32_t index = 0; index < link_count; ++index) {
        LinkRegion link{reader.string(), read_box(reader), reader.boolean(), reader.u32()};
        if (link.href.empty() || link.bounds.width <= 0 || link.bounds.height <= 0)
            throw std::invalid_argument("Invalid HTML scene link region");
        scene.links.push_back(std::move(link));
    }
	const auto media_count = reader.count(max_media_regions);
	scene.media_regions.reserve(media_count);
	std::size_t media_source_count = 0;
	for (std::uint32_t index = 0; index < media_count; ++index) {
		MediaRegion media;
		media.source = reader.string();
		media.media_type = reader.string();
		const auto alternative_count = reader.count(max_media_sources_per_region - 1);
		media.alternative_sources.reserve(alternative_count);
		for (std::uint32_t alternative = 0; alternative < alternative_count; ++alternative)
			media.alternative_sources.push_back({reader.string(), reader.string()});
		media_source_count += 1 + media.alternative_sources.size();
		media.bounds = read_box(reader);
		media.kind = static_cast<MediaKind>(reader.u8());
		media.controls = reader.boolean();
		media.autoplay = reader.boolean();
		media.loop = reader.boolean();
		media.muted = reader.boolean();
		media.scroll_region = reader.u32();
		if (media.source.empty() || media.source.size() > 64U * 1024U ||
			media.media_type.size() > 4096U || media.bounds.width <= 0 || media.bounds.height <= 0 ||
			media_source_count > max_media_sources ||
			(media.kind != MediaKind::Audio && media.kind != MediaKind::Video))
			throw std::invalid_argument("Invalid HTML scene media region");
		for (const auto& alternative : media.alternative_sources)
			if (alternative.source.empty() || alternative.source.size() > 64U * 1024U ||
				alternative.media_type.size() > 4096U)
				throw std::invalid_argument("Invalid HTML scene media source");
		scene.media_regions.push_back(std::move(media));
	}
	scene.horizontal_scroll_regions = read_horizontal_scroll_regions(reader);
	for (const auto& link : scene.links)
		if (link.scroll_region > scene.horizontal_scroll_regions.size())
			throw std::invalid_argument("HTML link refers to an unknown scroll region");
	for (const auto& media : scene.media_regions)
		if (media.scroll_region > scene.horizontal_scroll_regions.size())
			throw std::invalid_argument("HTML media refers to an unknown scroll region");
    const auto command_count = reader.count(max_commands);
    scene.commands.reserve(command_count);
    std::size_t glyph_count = 0;
    for (std::uint32_t index = 0; index < command_count; ++index) {
        auto command = read_command(reader, glyph_count);
        if ((command.kind == CommandKind::Text || command.kind == CommandKind::TextShadow) &&
            (command.font == 0 || font_ids.find(command.font) == font_ids.end()))
            throw std::invalid_argument("HTML text command refers to an unknown font");
        if (command.text_node != 0) {
            const auto node = text_node_sizes.find(command.text_node);
            if ((command.kind != CommandKind::Text && command.kind != CommandKind::TextShadow) ||
                node == text_node_sizes.end() || command.source_begin > command.source_end ||
                command.source_end > node->second)
                throw std::invalid_argument("HTML command has an invalid text source");
            if (command.shaped_text) for (const auto& run : command.shaped_text->runs) {
                if (run.source_begin < command.source_begin || run.source_end > command.source_end ||
                    run.source_begin > run.source_end)
                    throw std::invalid_argument("HTML shaped run has an invalid text source");
                for (const auto& glyph : run.glyphs)
                    if (glyph.source_begin < command.source_begin || glyph.source_end > command.source_end ||
                        glyph.source_begin > glyph.source_end)
                        throw std::invalid_argument("HTML glyph has an invalid text source");
            }
        } else if (command.source_begin != 0 || command.source_end != 0) {
            throw std::invalid_argument("Generated HTML command has a non-empty text source");
        }
        scene.commands.push_back(std::move(command));
    }
	validate_horizontal_scroll_regions(scene);
	scene.fragmentation_breaks = read_fragmentation_breaks(reader);
	validate_fragmentation_breaks(scene);
	scene.table_fragmentation_contexts = read_table_fragmentation_contexts(reader);
	validate_table_fragmentation_contexts(scene);
	validate_command_table_fragment_edges(scene);
    scene.warnings = read_strings(reader);
    const auto svg_count = reader.count(max_misc);
    scene.svgs.reserve(svg_count);
    for (std::uint32_t index = 0; index < svg_count; ++index)
        scene.svgs.push_back({reader.string(), reader.string(), reader.string()});
    scene.footnotes_in_flow = reader.boolean();
    read_flow_fragments(reader, scene);
    read_math(reader, scene);
    read_reading_order(reader, scene);
    if (!reader.done()) throw std::invalid_argument("Trailing bytes in HTML scene cache");
    return scene;
}

} // namespace

std::vector<std::uint8_t> serialize_scene(const Scene& scene) {
    const auto payload = serialize_payload(scene);
    Writer writer;
    writer.raw(magic.data(), magic.size());
    writer.u32(scene_cache_version);
    writer.u32(static_cast<std::uint32_t>(payload.size()));
    writer.u64(checksum(payload));
    writer.raw(payload.data(), payload.size());
    return std::move(writer.out);
}

Scene deserialize_scene(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > max_cache_bytes) throw std::invalid_argument("HTML scene cache exceeds 256 MiB");
    Reader reader(bytes);
    const auto file_magic = reader.raw(magic.size());
    if (!std::equal(file_magic.begin(), file_magic.end(), magic.begin()))
        throw std::invalid_argument("Invalid HTML scene cache magic");
    if (reader.u32() != scene_cache_version)
        throw std::invalid_argument("Unsupported HTML scene cache version");
    const auto size = reader.u32();
    const auto expected_checksum = reader.u64();
    const auto payload = reader.raw(size);
    if (!reader.done()) throw std::invalid_argument("Trailing bytes after HTML scene cache payload");
    if (checksum(payload) != expected_checksum)
        throw std::invalid_argument("Corrupt HTML scene cache checksum");
    return deserialize_payload(payload);
}

struct SceneWindowIndex::Impl {
    static constexpr float tile_height = 512.f;
    static constexpr std::int64_t maximum_direct_tiles = 32;
    static constexpr std::int64_t maximum_query_tiles = 4096;
    static constexpr std::size_t no_state = std::numeric_limits<std::size_t>::max();

    enum class StateKind { Clip, Opacity };
    struct OpenState { StateKind kind; std::size_t begin; };
    struct Entry {
        std::size_t command;
        float top;
        float bottom;
    };
    struct Query {
        std::vector<std::size_t> commands;
        std::size_t inspected = 0;
    };

    explicit Impl(const Scene& scene)
        : parent_state(scene.commands.size(), no_state),
          state_end(scene.commands.size(), no_state), math(scene.math) {
        validate_flow_fragments(scene);
        validate_math(scene);
        if (has_reading_order(scene)) validate_reading_order(*scene.reading_order, scene);
        std::vector<OpenState> states;
        states.reserve(32);
        for (std::size_t index = 0; index < scene.commands.size(); ++index) {
            const auto& command = scene.commands[index];
            const bool clip_begin = command.kind == CommandKind::Clip ||
                command.kind == CommandKind::ClipPath;
            const bool clip_end = command.kind == CommandKind::Restore;
            const bool opacity_begin = command.kind == CommandKind::OpacityBegin;
            const bool opacity_end = command.kind == CommandKind::OpacityEnd;
            parent_state[index] = states.empty() ? no_state : states.back().begin;
            if (clip_begin || opacity_begin) {
                states.push_back({clip_begin ? StateKind::Clip : StateKind::Opacity, index});
                continue;
            }
            if (clip_end || opacity_end) {
                const auto expected = clip_end ? StateKind::Clip : StateKind::Opacity;
                if (states.empty() || states.back().kind != expected)
                    throw std::invalid_argument("Unbalanced HTML scene paint state");
                const auto begin = states.back().begin;
                states.pop_back();
                state_end[begin] = index;
                continue;
            }
            if (command.viewport_fixed) {
                fixed.push_back({index, command.box.y, command.box.y + command.box.height});
                continue;
            }
            if (!std::isfinite(command.box.y) || !std::isfinite(command.box.height) ||
                command.box.height <= 0) continue;
            const auto end = command.box.y + command.box.height;
            if (!std::isfinite(end)) {
                long_entries.push_back({index, command.box.y, end});
                continue;
            }
            const auto first = tile(command.box.y);
            const auto last = tile(std::nextafter(end, -std::numeric_limits<float>::infinity()));
            const auto span = first && last ?
                static_cast<long double>(*last) - static_cast<long double>(*first) : -1.L;
            if (!first || !last || span < 0 || span > maximum_direct_tiles) {
                long_entries.push_back({index, command.box.y, end});
                continue;
            }
            const Entry entry{index, command.box.y, end};
            for (auto bucket = *first;; ++bucket) {
                tiles[bucket].push_back(entry);
                if (bucket == *last) break;
            }
        }
        if (!states.empty()) throw std::invalid_argument("Unbalanced HTML scene paint state");
    }

    static std::optional<std::int64_t> tile(float value) {
        if (!std::isfinite(value)) return std::nullopt;
        const auto result = std::floor(static_cast<double>(value) / tile_height);
        if (result < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
            result > static_cast<double>(std::numeric_limits<std::int64_t>::max()))
            return std::nullopt;
        return static_cast<std::int64_t>(result);
    }

    static bool intersects(const Entry& entry, float top, float bottom) {
        return entry.top < bottom && entry.bottom > top;
    }

    Query candidates(float top, float bottom) const {
        validate_window(top, bottom);
        std::unordered_set<std::size_t> unique;
        unique.reserve(fixed.size() + long_entries.size() + 64);
        std::size_t inspected = fixed.size() + long_entries.size();
        for (const auto& entry : fixed) unique.insert(entry.command);
        for (const auto& entry : long_entries)
            if (intersects(entry, top, bottom)) unique.insert(entry.command);

        const auto first = tile(top);
        const auto last = tile(std::nextafter(bottom, -std::numeric_limits<float>::infinity()));
        if (first && last && *last >= *first) {
            const auto span = static_cast<long double>(*last) - static_cast<long double>(*first);
            if (span <= maximum_query_tiles) {
                for (auto bucket = *first;; ++bucket) {
                    const auto found = tiles.find(bucket);
                    if (found != tiles.end()) {
                        inspected += found->second.size();
                        for (const auto& entry : found->second)
                            if (intersects(entry, top, bottom)) unique.insert(entry.command);
                    }
                    if (bucket == *last) break;
                }
            } else {
                for (const auto& [bucket, entries] : tiles) {
                    if (bucket < *first || bucket > *last) continue;
                    inspected += entries.size();
                    for (const auto& entry : entries)
                        if (intersects(entry, top, bottom)) unique.insert(entry.command);
                }
            }
        }
        // A single hit on the rule of a fraction also selects its numerator
        // and denominator. Expand each matching expression only once.
        if (!math.empty() && !unique.empty()) {
            std::unordered_set<const MathBox*> roots;
            for (const auto index : unique) {
                const auto formula = std::upper_bound(math.begin(), math.end(), index,
                    [](std::size_t i, const auto& m) { return i < m.nodes.front().command_end; });
                if (formula != math.end() && index >= formula->nodes.front().command_begin)
                    roots.insert(&formula->nodes.front());
            }
            for (const auto* root : roots)
                for (auto i = root->command_begin; i < root->command_end; ++i) unique.insert(i);
        }
        return {{unique.begin(), unique.end()}, inspected};
    }

    static void validate_window(float top, float bottom) {
        if (!std::isfinite(top) || !std::isfinite(bottom) || top < 0 || bottom <= top)
            throw std::invalid_argument("Invalid HTML scene projection window");
    }

    std::vector<std::size_t> parent_state;
    std::vector<std::size_t> state_end;
    const std::vector<MathExpression>& math;
    std::unordered_map<std::int64_t, std::vector<Entry>> tiles;
    std::vector<Entry> long_entries;
    std::vector<Entry> fixed;
};

SceneWindowIndex::SceneWindowIndex(const Scene& scene)
    : scene_(scene), impl_(std::make_unique<Impl>(scene)) {}

SceneWindowIndex::~SceneWindowIndex() = default;

std::size_t SceneWindowIndex::candidate_command_count(float top, float bottom) const {
    return impl_->candidates(top, bottom).commands.size();
}

std::size_t SceneWindowIndex::inspected_command_count(float top, float bottom) const {
    return impl_->candidates(top, bottom).inspected;
}

Scene SceneWindowIndex::project(float top, float bottom) const {
    auto selected = impl_->candidates(top, bottom).commands;
    std::unordered_set<std::size_t> keep(selected.begin(), selected.end());
    keep.reserve(selected.size() * 2 + 16);
    for (const auto command : selected) {
        auto state = impl_->parent_state[command];
        while (state != Impl::no_state) {
            keep.insert(state);
            const auto end = impl_->state_end[state];
            if (end == Impl::no_state)
                throw std::invalid_argument("Unbalanced HTML scene paint state");
            keep.insert(end);
            state = impl_->parent_state[state];
        }
    }
    selected.assign(keep.begin(), keep.end());
    std::sort(selected.begin(), selected.end());

    const auto intersects = [top, bottom](const Box& box) {
        return std::isfinite(box.y) && std::isfinite(box.height) && box.height > 0 &&
            box.y < bottom && box.y + box.height > top;
    };
    const auto& scene = scene_;
    if (!std::isfinite(top) || !std::isfinite(bottom) || top < 0 || bottom <= top)
        throw std::invalid_argument("Invalid HTML scene projection window");

    Scene projected;
    projected.width = scene.width;
    projected.height = scene.height;
	projected.fragmentation_breaks = scene.fragmentation_breaks;
	projected.table_fragmentation_contexts = scene.table_fragmentation_contexts;
	projected.horizontal_scroll_regions = scene.horizontal_scroll_regions;
    projected.font_faces = scene.font_faces;
    projected.warnings = scene.warnings;
    // Anchors are compact navigation metadata. Retain all of them so a caller
    // can locate a fragment and request the correct window without replaying
    // every glyph command first.
    projected.anchors = scene.anchors;
    projected.footnotes_in_flow = scene.footnotes_in_flow;
    if (has_reading_order(scene)) projected.reading_order = scene.reading_order;

    std::unordered_set<std::uint32_t> font_ids;
    std::unordered_set<std::uint32_t> text_node_ids;
    std::unordered_set<std::string> svg_keys;
    projected.commands.reserve(selected.size());
    auto fragment = scene.flow_fragments.begin();
    const auto end = scene.flow_fragments.end();
    auto formula = scene.math.begin();
    for (const auto index : selected) {
        if (formula != scene.math.end() && index >= formula->nodes.front().command_end)
            formula = std::upper_bound(formula, scene.math.end(), index,
                [](std::size_t i, const auto& m) { return i < m.nodes.front().command_end; });
        if (formula != scene.math.end() && index == formula->nodes.front().command_begin) {
            auto& copy = projected.math.emplace_back(*formula++);
            // Every command in the root interval was retained, so all
            // descendants shift by the same number of skipped commands.
            const auto removed = static_cast<std::uint32_t>(index - projected.commands.size());
            for (auto& node : copy.nodes) {
                node.command_begin -= removed;
                node.command_end -= removed;
            }
        }
        // Jump over unselected pages instead of scanning the full chapter
        // on every window query. Use final paint order, including clip pairs.
        if (fragment != end && index >= fragment->command_end)
            fragment = std::upper_bound(fragment, end, index,
                [](std::size_t i, const auto& f) { return i < f.command_end; });
        if (fragment != end && index >= fragment->command_begin) {
            auto& parts = projected.flow_fragments;
            const auto position = static_cast<std::uint32_t>(projected.commands.size());
            if (parts.empty() || parts.back().page != fragment->page || parts.back().column != fragment->column) {
                parts.push_back(*fragment);
                parts.back().command_begin = position;
            }
            parts.back().command_end = position + 1;
        }
        const auto& command = scene.commands[index];
        projected.commands.push_back(command);
        if (command.kind == CommandKind::Text || command.kind == CommandKind::TextShadow)
            font_ids.insert(command.font);
        if (!projected.reading_order && command.text_node != 0) text_node_ids.insert(command.text_node);
        if (command.kind == CommandKind::Svg) svg_keys.insert(command.text);
    }
    for (const auto& font : scene.fonts)
        if (font_ids.contains(font.id)) projected.fonts.push_back(font);
    if (projected.reading_order) {
        // Source ranges are chapter-wide even when the window contains no ink.
        projected.text_nodes = scene.text_nodes;
    } else {
        for (const auto& node : scene.text_nodes)
            if (text_node_ids.contains(node.id)) projected.text_nodes.push_back(node);
    }
    for (const auto& svg : scene.svgs)
        if (svg_keys.contains(svg.key)) projected.svgs.push_back(svg);
    for (const auto& link : scene.links) {
		if (intersects(link.bounds)) projected.links.push_back(link);
	}
	for (const auto& media : scene.media_regions) {
		if (intersects(media.bounds)) projected.media_regions.push_back(media);
    }
    return projected;
}

Scene project_scene_window(const Scene& scene, float top, float bottom) {
    return SceneWindowIndex(scene).project(top, bottom);
}

void rebind_scene_fonts(Scene& scene, Platform& platform) {
    for (const auto& face : scene.font_faces) platform.font_face(face);
    std::unordered_map<std::uint32_t, std::uint32_t> mapping;
    mapping.reserve(scene.fonts.size());
    for (auto& definition : scene.fonts) {
        const auto old_id = definition.id;
        const auto font = platform.font_with_style(definition.families, definition.size,
                                        definition.weight, definition.italic,
                                        definition.decoration, definition.letter_spacing,
                                        definition.features, definition.oblique, definition.oblique_angle,
                                        definition.synthesis);
        if (font.id == 0 || !mapping.emplace(old_id, font.id).second)
            throw std::runtime_error("Could not rebind HTML scene font");
        definition.id = font.id;
    }
    for (auto& command : scene.commands) {
        if (command.kind != CommandKind::Text && command.kind != CommandKind::TextShadow) continue;
        const auto found = mapping.find(command.font);
        if (found == mapping.end()) throw std::runtime_error("Missing rebound HTML scene font");
        command.font = found->second;
    }
}

} // namespace bookcore::html
