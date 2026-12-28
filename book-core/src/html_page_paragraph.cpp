#include "html_page_paragraph.h"
#include "book/core/text_itemizer.h"
#include "html_page_list.h"
#include "html_page_typography.h"
#include "html_text.h"
#include "hyphenation.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace bookcore::html::typeset {
namespace {

// Quotes belong to the Latin word they touch, for its kerning. Beside
// ideographs they are punctuation of their own.
bool latin_quote(std::span<const std::string> clusters, std::size_t at) {
    const auto quote = [&](std::size_t i) {
        const auto c = first_codepoint(clusters[i]);
        return c == 0x2018 || c == 0x2019 || c == 0x201c || c == 0x201d;
    };
    if (!quote(at)) return false;
    bool letter = false;
    const auto side = [&](int step) {
        auto i = static_cast<std::ptrdiff_t>(at) + step;
        const auto count = static_cast<std::ptrdiff_t>(clusters.size());
        // ASCII punctuation may end a Chinese sentence as well.
        for (int left = 16; left && i >= 0 && i < count; --left, i += step) {
            if (quote(static_cast<std::size_t>(i))) continue;
            const auto c = first_codepoint(clusters[static_cast<std::size_t>(i)]);
            if (c >= 128 || !std::ispunct(static_cast<int>(c))) break;
            letter = true;
        }
        if (i < 0 || i >= count) return true;
        const auto& next = clusters[static_cast<std::size_t>(i)];
        if (whitespace(next)) return true;
        if (has_cjk_typographic_context(next) || orientation(next) != Orientation::R) return false;
        const auto c = first_codepoint(next);
        letter |= c < 0x2000;
        return true;
    };
    const bool before = side(-1), after = side(1);
    return before && after && letter;
}

// Only a word of a left-to-right run has breaks of its own (inner).
bool written_right_to_left(std::string_view cluster) {
    const auto c = first_codepoint(cluster);
    return (c >= 0x590 && c < 0x900) || (c >= 0xfb1d && c < 0xfe00) || (c >= 0xfe70 && c < 0xff00) ||
           (c >= 0x10800 && c < 0x11000) || (c >= 0x1e800 && c < 0x1f000);
}

// The part of an object above the baseline. `own` is that of its content.
float object_ascent(const Block& b, const detail::InlineAlign& at, float size, float own) {
    const bool known = at.text_ascent > 0;
    switch (at.align) {
    case detail::ImageAlign::Middle: return (size + (known ? at.x_height : b.x_height)) / 2 + at.baseline_shift;
    case detail::ImageAlign::TextBottom: return size - (known ? at.text_descent : b.descent) + at.baseline_shift;
    case detail::ImageAlign::TextTop: return (known ? at.text_ascent : b.ascent) + at.baseline_shift;
    default: return own + at.baseline_shift;  // raised or lowered with its text
    }
}

float image_ascent(const Block& b, const detail::InlineImage& image, float size) {
    if (image.vertical) {
        switch (image.align) {
        case detail::ImageAlign::Baseline:
        case detail::ImageAlign::Middle: return size / 2;
        case detail::ImageAlign::TextTop:
        case detail::ImageAlign::Top: return (b.ascent + b.descent) / 2;
        case detail::ImageAlign::TextBottom:
        case detail::ImageAlign::Bottom: return size - (b.ascent + b.descent) / 2;
        case detail::ImageAlign::Super: return size / 2 + b.ascent * 0.25f;
        case detail::ImageAlign::Sub: return std::max(0.f, size / 2 - b.ascent * 0.25f);
        default: return size / 2;
        }
    }
    return object_ascent(b, image, size, size);
}

} // namespace

// The words on a first line of another style depend on their width in
// that style: the paragraph is broken in it first, and its first line
// then stays as found.
void ParagraphBuilder::prepare(const Block& b, float width, CellWidths* intrinsic,
                               bool retain) {
    if (intrinsic || !has_first_line(b)) {
        p.first_line.reset();
        return prepare_text(b, width, intrinsic, retain);
    }
    const auto start = p.shaped;
    if (!p.frozen) {
        p.first_line = FirstLineEnd{};
        prepare_text(b, width);
        if (p.lines.size() > 1) p.first_line = first_line_end(b, p.lines[1].begin);
    } else {
        p.first_line = p.frozen->first_line;
        if (p.first_line->piece == FirstLineEnd::none) throw std::invalid_argument("Missing end of the first line");
    }
    if (p.first_line->piece != FirstLineEnd::none) prepare_text(b, width);
    p.paragraph_start = start;
}

FirstLineEnd ParagraphBuilder::first_line_end(const Block& b, std::size_t at) const {
    FirstLineEnd end;
    const auto& atom = p.atoms.at(at);
    for (std::uint32_t n = 0; atom.span && n < b.pieces.size(); ++n) {
        for (const auto* spans : {&b.pieces[n].first_line, &b.pieces[n].base})
            if (!spans->empty() && atom.span >= &spans->front() && atom.span <= &spans->back())
                return {n, static_cast<std::uint32_t>(atom.span - &spans->front()), atom.offset, p.first_line_mark};
    }
    const auto next = std::ranges::upper_bound(p.piece_atoms, at);
    end.piece = next == p.piece_atoms.begin() ? 0 : static_cast<std::uint32_t>(next - p.piece_atoms.begin() - 1);
    return end;
}

void ParagraphBuilder::prepare_within(const Block& b, float width, float room, CellWidths* intrinsic) {
    struct Restore {
        float& target;
        float saved;
        ~Restore() { target = saved; }
    } restore{line_room, line_room};
    line_room = room;
    prepare(b, width, intrinsic);
}

// The measured width includes a visible discretionary mark and excludes
// collapsible line-end whitespace. Only non-final justified lines can
// give up part of their natural space.
double ParagraphBuilder::line_width(const LineMetrics& line, bool shrink) const {
    auto stop = line.end;
    if (stop > line.begin && (p.atoms[stop - 1].newline || p.atoms[stop - 1].space)) --stop;
    double advance = 0, spaces = 0;
    for (auto i = line.begin; i < stop; ++i) {
        advance += p.atoms[i].advance();
        if (p.atoms[i].space) spaces += p.atoms[i].advance();
    }
    if (shrink && line.end != p.atoms.size() && !p.atoms[line.end - 1].newline &&
        options.paragraph == ParagraphStrategy::Optimized)
        advance -= detail::max_space_shrink * spaces;
    return advance;
}

Cell ParagraphBuilder::shape(const Span& span, std::string_view utf8, std::uint32_t offset, Orientation vo,
                             bool rtl, std::uint32_t script,
                             std::string_view context, std::uint32_t context_begin,
                             std::uint32_t width_feature) {
    if ((p.shaped++ % 128) == 0) platform.check_cancelled();
    if (p.shaped > 500000) throw std::length_error("Shaping limit reached");
    const bool small = shaper.small_capital(span, offset);
    std::optional<Style> reduced;
    if (small) {
        reduced = span.style;
        reduced->font = reduced->small_font;
        reduced->transform = TextTransform::Uppercase;
    }
    const auto& style = small ? *reduced : span.style;
    const auto& definition = shaper.definition(style.font);
    const auto start = span.begin + offset;
    const auto source_size = static_cast<std::uint32_t>(utf8.size());
    std::string transformed, around;
    if (style.transform != TextTransform::None) {
        // Generated hyphens and list labels are shaped from a nodeless
        // span: they start a word and have no source context.
        transformed.assign(utf8);
        apply_text_transform(transformed, style.transform, shaper.starts_word(span, start));
        // Its letters join in the context they are painted in.
        if (utf8 != transformed && context_begin <= context.size() && utf8.size() == transformed.size() &&
            context.substr(context_begin, utf8.size()) == utf8) {
            around.assign(context);
            around.replace(context_begin, transformed.size(), transformed);
            context = around;
        }
        utf8 = transformed;
    }
    auto token = shaper.shape_token(style, utf8, start, vo, rtl, script, context, context_begin, width_feature,
                                    small ? style.size * text::small_caps_scale : style.size);
    const bool upright = token.upright;
    auto result = token.at(start);
    Cell cell;
    cell.size = style.size;
    cell.hidden = style.hidden;
    cell.background = style.background;
    cell.decorations = style.decorations;
    cell.frame = style.frame;
    cell.fade = style.fade;
    cell.shadows = style.shadows;
    cell.color = style.color;
    cell.ascent = !axes.vertical() && style.ascent > 0 ? style.size * style.ascent : result->em_ascent;
    cell.baseline_shift = style.baseline_shift;
    place_relative(axes, cell, style);
    cell.leading = style.leading;
    if (style.fits_faces && !axes.vertical() && result->ascent + result->descent > style.leading + .01f) {
        cell.rise = result->ascent;
        cell.fall = result->descent;
    }
    const float natural = upright ? result->y_advance : result->x_advance;
    // An invisible format character is not a letter to space.
    cell.advance = std::max(0.f, natural + (token.host || natural == 0 ? 0.f : definition.letter_spacing));
    if (style.word_spacing && !upright && (utf8 == "\u00a0" || (!utf8.empty() && whitespace(utf8))))
        cell.advance = std::max(0.f, cell.advance + style.word_spacing *
            (utf8 == "\u00a0" || (style.white_space != WhiteSpace::Pre &&
                                    style.white_space != WhiteSpace::PreWrap) ? 1 : utf8.size()));
    if (style.frame && span.node && !axes.vertical()) {
        std::uint32_t bit = 1;
        for (const auto* f = style.frame.get(); f; f = f->outer.get(), bit <<= 1) {
            const auto it = p.frame_edges.find(f);
            if (it == p.frame_edges.end()) break;
            const auto& e = it->second;
            const bool starts = span.node == e.first_node && start == e.first && !f->opened;
            const bool ends = span.node == e.last_node && start + source_size == e.last && !f->closed;
            if (f->rtl ? ends : starts) add_edge(cell, *f, bit, true);
            if (f->rtl ? starts : ends) add_edge(cell, *f, bit, false);
        }
    }
    cell.advance = std::max(0.f, cell.advance);  // a negative margin
    cell.area = !axes.vertical() ? style.size * style.area : style.size;
    auto& c = cell.command;
    c.kind = CommandKind::Text;
    c.text = token.host && whitespace(utf8) ? std::string_view(" ") : utf8;
    c.text_offset_x = token.offset_x;
    c.font = style.font;
    c.color = style.color;
    c.text_node = span.generated ? 0 : span.node;
    c.link = span.link;
    c.source_begin = span.generated ? 0 : start;
    c.source_end = span.generated ? 0 : start + static_cast<std::uint32_t>(utf8.size());
    c.text_axis = !axes.vertical() ? TextAxis::Horizontal :
                    upright ? TextAxis::VerticalUpright : TextAxis::VerticalSideways;
    c.shaped_text = std::move(result);
    return cell;
}

Cell ParagraphBuilder::mark(const Span& span) {
    const bool has_hyphen = shaper.host_text(span.style) ||
        std::ranges::any_of(shaper.cascade_for(span.style).faces, [](const auto& f) { return f.has_glyph(0x2010); });
    auto cell = shape({0, 0, 0, span.style}, has_hyphen ? "‐" : "-", 0, Orientation::R);
    // It has blank sides in many Chinese and Japanese fonts.
    if (has_hyphen && !shaper.host_text(span.style))
        if (auto common = shape({0, 0, 0, span.style}, "-", 0, Orientation::R);
            common.advance > 0 && cell.advance > common.advance * 1.2f) cell = std::move(common);
    cell.command.source_end = 0;
    return cell;
}

// The text as the reader sees it, where a font shows other characters
// than those written. Null when there is no such font.
std::optional<std::string> ParagraphBuilder::encoded_text(const std::string& plain) {
    std::optional<std::string> meant;
    std::size_t start = 0;
    for (const auto& atom : p.atoms) {
        const auto from = std::exchange(start, atom.end);
        if (!atom.span || atom.space || atom.newline || atom.span->combine) continue;
        const auto part = shaper.encoded_text(atom.span->style, std::string_view(plain).substr(from, atom.end - from));
        if (!part) continue;
        if (!meant) meant = plain;
        meant->replace(from, part->size(), *part);
    }
    return meant;
}

void ParagraphBuilder::prepare_text(const Block& b, float width, CellWidths* intrinsic,
                                    bool retain) {
    platform.check_cancelled();
    p.paragraph_start = p.shaped;
    if (p.reflow && p.reflow->source == &b && p.measure == width && !intrinsic) {
        // Keep the same work budget and checkpoint bytes as cold layout.
        // A caption or note runs in a separate workspace, so the bidi
        // analysis still belongs to this exact unbroken item stream.
        p.shaped += p.reflow->cost;
        if (p.shaped > 500000) throw std::length_error("Shaping limit reached");
        p.atoms = p.reflow->original;
        return select_lines(b, p.reflow->items, p.reflow->capped, p.reflow->trims);
    }
    p.reflow.reset();
    p.outside_marker.reset();
    p.measure = width;
    p.atoms.clear();
    p.reserved_cuts = 0;
    note_frame_edges(b);
    std::string plain;
    std::vector<detail::ParagraphBidi::Control> controls;
    std::vector<std::pair<std::size_t, std::size_t>> isolated;
    std::size_t bytes = 0;
    const bool inside_marker = !intrinsic && b.marker && !b.pieces.empty() && add_marker(b, plain);
    // Words that may break anywhere are shaped whole too, up to this many
    // places in a paragraph. Beyond them each letter stands by itself.
    std::size_t may_break = 0;
    const auto consume = [&](const Span& s, Row* row, bool annotation, std::uint32_t from = 0,
                             std::uint32_t to = FirstLineEnd::none) {
        const auto value = shaper.content(s).substr(0, to);
        if (from > value.size()) throw std::invalid_argument("Invalid end of the first line");
        bytes += value.size() - from;
        if (bytes > 256 * 1024) throw std::length_error("Paragraph exceeds 256 KiB");
        if (s.combine && axes.vertical()) {
            platform.check_cancelled();
            if (++p.shaped > 500000) throw std::length_error("Shaping limit reached");
            Cell cell;
            cell.command = combine_upright(s, value, shaper.faces_for(s.style), shaper.definition(s.style.font));
            cell.hidden = s.style.hidden;
            cell.size = s.style.size;
            cell.advance = cell.command.text_axis == TextAxis::VerticalCombined ? cell.size : 0;
            cell.ascent = cell.command.shaped_text->em_ascent;
            cell.leading = s.style.leading;
            if (!annotation) {
                isolated.emplace_back(plain.size(), value.size());
                plain += value;
            }
            if (row) row->add(std::move(cell));
            else {
                auto& atom = p.atoms.emplace_back();
                atom.span = &s;
                atom.orientation = Orientation::U;
                atom.base.add(std::move(cell));
                atom.end = plain.size();
            }
            return;
        }
        const auto clusters = grapheme_clusters(std::string(value.substr(from)), s.style.language);
        // The same clusters as the font shows them.
        std::vector<std::string> shown;
        if (const auto seen = shaper.encoded_text(s.style, value.substr(from))) {
            std::size_t at = 0;
            for (const auto& c : clusters) {
                shown.push_back(seen->substr(at, c.size()));
                at += c.size();
            }
        }
        const auto axis = [&](std::size_t i) {
            if (s.style.orientation == "upright") return Orientation::U;
            if (s.style.orientation == "sideways") return Orientation::R;
            if (!axes.vertical() && latin_quote(clusters, i)) return Orientation::R;
            return orientation(shown.empty() ? clusters[i] : shown[i]);
        };
        const bool preserve_newlines = s.style.white_space == WhiteSpace::Pre ||
                                       s.style.white_space == WhiteSpace::PreWrap ||
                                       s.style.white_space == WhiteSpace::PreLine;
        const bool preserve_spaces = s.style.white_space == WhiteSpace::Pre ||
                                     s.style.white_space == WhiteSpace::PreWrap;
        const auto is_line_break = [](std::string_view cluster) {
            return cluster == "\n" || cluster == "\r" || cluster == "\r\n";
        };
        std::uint32_t offset = from;
        for (std::size_t i = 0; i < clusters.size();) {
            if (preserve_newlines && !row && is_line_break(clusters[i])) {
                const auto len = clusters[i++].size();
                if (!preserve_spaces) trim_space(plain, &s, offset);
                if (!annotation) plain += '\n';
                auto& br = p.atoms.emplace_back();
                br.newline = true;
                br.end = plain.size();
                offset += len;
                continue;
            }
            const auto vo = axis(i);
            const bool space = whitespace(clusters[i]);
            const bool collapsible_space = space && !preserve_spaces;
            auto length = clusters[i++].size();
            if (collapsible_space) {
                while (i < clusters.size() && whitespace(clusters[i]) &&
                       !(preserve_newlines && !row && is_line_break(clusters[i])))
                    length += clusters[i++].size();
                if (!row && (p.atoms.empty() || p.atoms.back().space || p.atoms.back().newline)) {
                    lose_space(s, s.begin + offset, s.begin + offset + static_cast<std::uint32_t>(length));
                    offset += length;
                    continue;
                }
            }
            begin_frames(s, s.begin + offset);
            // Keep Latin words together for kerning and ligatures. Bound
            // shaping work for unbroken identifiers, then split at EGCs.
            // Word spacing widens a no-break space, which is then a word.
            const auto spaced = [&](std::size_t at) { return s.style.word_spacing && clusters[at] == "\u00a0"; };
            const bool split = b.word_break == WordBreak::BreakAll &&
                               (may_break >= cut_limit / 2 || written_right_to_left(clusters[i - 1]));
            if (!space && !spaced(i - 1) && vo == Orientation::R && !split &&
                !(b.justify && b.text_justify == TextJustify::InterCharacter) &&
                !shaper.definition(s.style.font).letter_spacing)
                while (i < clusters.size() && length < 128 && !whitespace(clusters[i]) && !spaced(i) &&
                       axis(i) == Orientation::R &&
                       (!s.style.small_font || clusters[i] == "\u00ad" ||
                        shaper.small_capital(s, offset + static_cast<std::uint32_t>(length)) == shaper.small_capital(s, offset))) {
                    if (b.word_break == WordBreak::BreakAll &&
                        (written_right_to_left(clusters[i]) || ++may_break >= cut_limit / 2)) break;
                    length += clusters[i++].size();
                }
            const auto emit = [&](std::uint32_t start, std::size_t len, Cell cell) {
                if (!annotation) {
                    if (collapsible_space) plain += ' ';
                    else plain.append(value.substr(start, len));
                }
                if (row) row->add(std::move(cell));
                else {
                    auto& atom = p.atoms.emplace_back();
                    atom.span = &s;
                    atom.offset = start;
                    atom.orientation = vo;
                    atom.base.add(std::move(cell));
                    atom.end = plain.size();
                    atom.space = collapsible_space;
                }
            };
            auto cell = shape(s, value.substr(offset, length), offset, vo);
            if (!space && !row && cell.advance > std::max(p.measure, text_limit(b, text_room, options)) + detail::line_rounding && length > 1 &&
                !fits_in_parts(b, cell, s, offset, vo)) {
                auto cursor = offset;
                for (const auto& part : grapheme_clusters(cell.command.text, s.style.language)) {
                    emit(cursor, part.size(), shape(s, part, cursor, vo));
                    cursor += part.size();
                }
            } else emit(offset, length, std::move(cell));
            offset += length;
        }
    };
    p.first_line_atoms = 0;
    p.piece_atoms.clear();
    for (const auto& piece : b.pieces) {
        const auto n = static_cast<std::uint32_t>(&piece - b.pieces.data());
        if (p.first_line) {
            p.piece_atoms.push_back(p.atoms.size());
            if (n == p.first_line->piece) p.first_line_atoms = p.atoms.size();
        }
        if (piece.math) {
            piece.math->each_span([&](const Span& s) { bytes += s.end - s.begin; });
            if (bytes > 256 * 1024) throw std::length_error("Paragraph exceeds 256 KiB");
            Cell cell;
            cell.fade = piece.fade;
            cell.frame = piece.frame;
            const bool vert = axes.vertical();
            const auto half = (b.leading - b.ascent - b.descent) / 2;
            const float phys_w = vert ? page_limit(axes, options) : p.measure;
            const float phys_h = vert ? p.measure : page_limit(axes, options);
            const float min_above = vert ? 0.f : b.ascent + half;
            const float min_below = vert ? 0.f : b.descent + half;
            cell.math = std::make_shared<MathLayout>(layout_math(*piece.math, {
                phys_w, phys_h, min_above, min_below,
                [this](const Style& style) -> const FontCascade& { return shaper.faces_for(style); },
                [this](auto id) -> const FontDefinition& { return shaper.definition(id); },
                [this](const Span& s) { return shaper.content(s); },
                [this] {
                    if ((p.shaped++ % 128) == 0) platform.check_cancelled();
                    if (p.shaped > 500000) throw std::length_error("Shaping limit reached");
                }}));
            if (vert) {
                cell.advance = cell.math->ascent + cell.math->descent;
                cell.size = cell.math->advance;
                cell.ascent = cell.size * 0.5f;
            } else {
                cell.advance = cell.math->advance;
                cell.ascent = cell.math->ascent;
                cell.size = cell.ascent + cell.math->descent;
            }
            begin_frames(cell);
            plain += "\uFFFC";
            auto& atom = p.atoms.emplace_back();
            atom.base.add(std::move(cell));
            atom.end = plain.size();
        } else if (piece.edge) {
            const auto& style = piece.edge->style;
            Cell cell;
            cell.size = style.size;
            cell.ascent = style.size * (style.ascent > 0 ? style.ascent : .88f);
            cell.area = axes.vertical() ? style.size : style.size * style.area;
            cell.baseline_shift = style.baseline_shift;
            place_relative(axes, cell, style);
            cell.leading = style.leading;
            cell.color = style.color;
            cell.hidden = style.hidden;
            cell.decorations = style.decorations;
            cell.shadows = style.shadows;
            cell.frame = style.frame;
            cell.fade = style.fade;
            const bool rtl = style.frame && style.frame->rtl;
            cell.opens = rtl ? piece.edge->closes : piece.edge->opens;
            cell.closes = rtl ? piece.edge->opens : piece.edge->closes;
            cell.advance = std::max(0.f, (cell.opens ? style.frame->start_edge() : 0) +
                                         (cell.closes ? style.frame->end_edge() : 0));
            cell.command.kind = CommandKind::Text;
            cell.command.font = style.font;
            cell.command.shaped_text = std::make_shared<ShapedText>();
            plain += "\u2060";
            auto& atom = p.atoms.emplace_back();
            atom.edge = true;
            atom.opening = piece.edge->opens && !piece.edge->closes;
            atom.base.add(std::move(cell));
            atom.end = plain.size();
        } else if (piece.inline_block) {
            auto cell = host.inline_block(*piece.inline_block, p.measure, b.leading,
                                          intrinsic ? std::min(page_limit(axes, options), line_room) : line_room);
            cell.ascent = object_ascent(b, piece.inline_block->line, cell.size, cell.ascent);
            cell.fade = piece.fade;
            cell.frame = piece.frame;
            begin_frames(cell);
            plain += "\uFFFC";
            auto& atom = p.atoms.emplace_back();
            atom.base.add(std::move(cell));
            atom.end = plain.size();
        } else if (piece.image && !piece.image->readable(platform)) {
            host.missing(*piece.image);
        } else if (piece.image) {
            const auto& image = *piece.image;
            const auto box = image.size(platform, options.fixed_canvas ? std::numeric_limits<float>::infinity() : p.measure,
                options.continuous ? std::numeric_limits<float>::infinity() :
                // Its line sets how high it is, but a column is only as wide as that.
                intrinsic ? std::min(axes.block_size(), std::max(1.f, line_room - image.margin.vertical())) : axes.block_size());
            if (!detail::InlineImage::visible(box)) continue;
            Cell cell;
            cell.image = &image;
            cell.fade = piece.fade;
            cell.frame = piece.frame;
            cell.command.kind = image.is_svg ? CommandKind::Svg : CommandKind::Image;
            cell.command.text = image.path;
            cell.command.box = box;
            cell.advance = box.width + image.margin.horizontal();
            cell.size = box.height + image.margin.vertical();
            cell.ascent = image_ascent(b, image, cell.size);
            begin_frames(cell);
            // U+FFFC belongs only to line-break and bidi analysis.
            // The image has its own anchor and no selectable text bytes.
            plain += "\uFFFC";
            auto& atom = p.atoms.emplace_back();
            atom.base.add(std::move(cell));
            atom.end = plain.size();
        } else if (!piece.control.empty()) {
            controls.push_back({plain.size(), piece.control});
        } else if (piece.newline) {
            trim_space(plain);
            plain += '\n';
            auto& br = p.atoms.emplace_back();
            br.newline = true;
            br.end = plain.size();
        } else if (piece.ruby) {
            Atom ruby;
            ruby.ruby = &piece;
            for (const auto& s : piece.base) consume(s, &ruby.base, false);
            for (const auto& s : piece.annotation) consume(s, &ruby.annotation, true);
            // An annotation row is exactly its em boxes, without a strut.
            for (auto& cell : ruby.annotation.cells)
                if (cell.command.shaped_text && !axes.vertical()) cell.ascent = cell.command.shaped_text->em_ascent;
            if (ruby.base.cells.empty()) throw std::invalid_argument("Missing ruby base");
            ruby.end = plain.size();
            p.atoms.push_back(std::move(ruby));
        } else {
            for (std::uint32_t i = 0; i < piece.base.size(); ++i) {
                const auto& s = piece.base[i];
                const auto at = p.first_line && !piece.first_line.empty() ?
                    std::pair(n, i) <=> std::pair(p.first_line->piece, p.first_line->span) : std::strong_ordering::greater;
                if (at > 0) {
                    consume(s, nullptr, false);
                } else if (at < 0) {
                    consume(piece.first_line[i], nullptr, false);
                } else {
                    if (p.first_line->offset) {
                        consume(piece.first_line[i], nullptr, false, 0, p.first_line->offset);
                        if (p.first_line->mark && !p.atoms.empty() && p.atoms.back().span == &piece.first_line[i])
                            p.atoms.back().base.add(mark(piece.first_line[i]));
                    }
                    p.first_line_atoms = p.atoms.size();
                    consume(s, nullptr, false, p.first_line->offset);
                }
            }
        }
    }
    trim_space(plain);
    // Actual contents govern break opportunities on either side. The
    // internal direction of a combined run cannot reorder its neighbors.
    const auto encoded = encoded_text(plain);
    const auto opportunities = compute_break_opportunities(encoded ? *encoded : plain, b.language, b.line_break, b.word_break);
    for (const auto& [at, length] : isolated) std::fill_n(plain.begin() + at, length, 'A');
    prepare_bidi(b, plain, encoded ? *encoded : plain, controls);
    allow_breaks(b, plain, opportunities, inside_marker);
    if (intrinsic) return measure_intrinsic(b, *intrinsic);
    plan(b, retain);
}

// Where the text of each inline box begins and ends in the block.
void ParagraphBuilder::note_frame_edges(const Block& b) {
    p.frame_edges.clear();
    if (axes.vertical()) return;
    const auto note = [&](const Span& s) {
        if (!s.style.frame || !s.node || s.end <= s.begin) return;
        unsigned depth = 0;
        for (const auto* f = s.style.frame.get(); f && depth < 64; f = f->outer.get(), ++depth) {
            auto [it, fresh] = p.frame_edges.try_emplace(f);
            if (fresh) it->second.first_node = s.node, it->second.first = s.begin;
            it->second.last_node = s.node;
            it->second.last = s.end;
        }
    };
    for (const auto& piece : b.pieces) {
        for (const auto& s : piece.base) note(s);
        for (const auto& s : piece.annotation) note(s);
    }
}

// Of the inline boxes that began with a collapsed space, those around this
// text begin with it.
void ParagraphBuilder::begin_frames(const Span& s, std::uint32_t at) {
    unsigned depth = 0;
    for (const auto* f = s.style.frame.get(); f && depth < 64; f = f->outer.get(), ++depth)
        if (const auto it = p.frame_edges.find(f); it != p.frame_edges.end() && it->second.waits) {
            it->second.first_node = s.node;
            it->second.first = at;
            it->second.waits = false;
        }
}

// The same with a picture, a formula or a box, which is not shaped again.
void ParagraphBuilder::begin_frames(Cell& cell) {
    std::uint32_t bit = 1;
    for (const auto* f = cell.frame.get(); f && bit; f = f->outer.get(), bit <<= 1)
        if (const auto it = p.frame_edges.find(f); it != p.frame_edges.end() && std::exchange(it->second.waits, false)) {
            it->second.first_node = 0;
            add_edge(cell, *f, bit, !f->rtl);
        }
}

// A space that collapses may have been the first or last text of the inline
// boxes around it. They begin with what follows it and end with what is before.
void ParagraphBuilder::lose_space(const Span& s, std::uint32_t from, std::uint32_t to) {
    unsigned depth = 0;
    for (const auto* f = s.style.frame.get(); f && depth < 64; f = f->outer.get(), ++depth) {
        const auto it = p.frame_edges.find(f);
        if (it == p.frame_edges.end()) break;
        auto& e = it->second;
        if (s.node == e.first_node && from == e.first && !f->opened) e.waits = true;
        if (s.node != e.last_node || to != e.last || f->closed) continue;
        if (p.atoms.empty() || p.atoms.back().newline || p.atoms.back().base.cells.empty()) continue;
        auto& atom = p.atoms.back();
        auto& cell = atom.base.cells.back();
        std::uint32_t bit = 1;
        const auto* around = cell.frame.get();
        while (around && around != f && bit) around = around->outer.get(), bit <<= 1;
        if (!around || !bit) continue;
        const float before = cell.advance;
        add_edge(cell, *f, bit, f->rtl);
        atom.base.advance += cell.advance - before;
        if (!atom.span) continue;
        e.last_node = atom.span->node;
        e.last = atom.span->node == s.node ? from : atom.span->end;
    }
}

// No space at the end of a line that is broken here, or of the paragraph.
// `to` is where the text of the span `within` has got to.
void ParagraphBuilder::trim_space(std::string& plain, const Span* within, std::uint32_t to) {
    if (p.atoms.empty() || !p.atoms.back().space) return;
    const auto* s = p.atoms.back().span;
    const auto from = s->begin + p.atoms.back().offset;
    p.atoms.pop_back();
    plain.pop_back();
    lose_space(*s, from, s == within ? s->begin + to : s->end);
}

// The marker of a list item stands outside of the text where there is room.
// Otherwise it is the first atom, and true.
bool ParagraphBuilder::add_marker(const Block& b, std::string& plain) {
    using Shape = ListMarker::Shape;
    const auto& m = *b.marker;
    const float near = std::max(2.f, m.style.size * 0.4f);
    const float ascent = m.style.size * m.style.ascent, arm = ascent * 2 / 3;
    Cell cell;
    if (m.image) {
        // Natural size, bottom edge on the first baseline.
        cell.image = m.image.get();
        cell.command.kind = CommandKind::Image;
        cell.command.text = m.image->path;
        cell.command.box = {0, 0, m.image->width, m.image->height};
        cell.advance = m.image->width;
        cell.size = m.image->height;
        cell.ascent = axes.vertical() ? cell.size / 2 : cell.size;
    } else if (m.shape != Shape::None) {
        // The size and place which browsers give to bullets.
        cell.command.kind = m.shape == Shape::Square ? CommandKind::Fill : CommandKind::Ellipse;
        cell.command.font = m.shape == Shape::Circle ? 1 : 0;
        cell.command.color = m.style.color;
        cell.advance = cell.size = (arm + 1) / 2;
        cell.ascent = ascent - (ascent - arm) * 1.5f;
    } else {
        const auto& label = m.text;
        const auto vo = m.style.orientation == "upright" ? Orientation::U :
                        m.style.orientation == "sideways" ? Orientation::R : orientation(label);
        cell = shape({0, 0, 0, m.style}, label, 0, vo, m.rtl);
        cell.command.source_end = 0;
    }
    // One space after an image (CSS Lists 3 §3.1).
    const float gap = m.image && !axes.vertical() ?
        shape({0, 0, 0, m.style}, " ", 0, Orientation::R).advance : near;
    // A bullet stands farther off where there is room.
    const float room = (b.rtl ? b.content.end : b.content.start) - m.inset - cell.advance;
    if (m.outside && room >= gap) {
        cell.trail = m.inset + (m.shape == Shape::None ? gap : std::clamp(arm + 2 - cell.advance, gap, room));
        p.outside_marker = std::move(cell);
        return false;
    }
    plain += "\uFFFC";
    auto& atom = p.atoms.emplace_back();
    const float apart = m.shape == Shape::None ? gap : std::max(gap, ascent + 1 - cell.advance);
    if (!b.rtl) atom.base.add(std::move(cell));
    Cell spacer{};
    spacer.hidden = true;
    spacer.advance = apart;
    spacer.size = m.style.size;
    spacer.leading = m.style.leading;
    spacer.ascent = m.style.size * m.style.ascent;
    atom.base.add(std::move(spacer));
    if (b.rtl) atom.base.add(std::move(cell));  // The row is in visual order.
    atom.end = plain.size();
    return true;
}

// Which atoms a line may end with, and where a long one may be divided.
void ParagraphBuilder::allow_breaks(const Block& b, const std::string& plain,
                                    const std::vector<unsigned char>& opportunities, bool inside_marker) {
    std::size_t before = 0;
    for (auto& atom : p.atoms) {
        atom.legal = atom.newline || atom.space || (atom.end && opportunities.at(atom.end - 1));
        if (atom.span && !atom.space && !atom.rtl && !atom.span->combine && atom.orientation == Orientation::R &&
            atom.span->style.white_space != WhiteSpace::Nowrap)
            for (auto i = before; i + 1 < atom.end; ++i)
                if (opportunities[i]) atom.inner.push_back(static_cast<std::uint32_t>(i + 1 - before));
        before = atom.end;
    }
    edge_breaks(b, plain);
    // Do not break between leading indentation spaces of a preformatted line
    // and the first non-space token; emergency wrapping still handles overlong indents.
    bool at_line_start = true;
    for (auto& atom : p.atoms) {
        if (atom.newline) { at_line_start = true; continue; }
        if (at_line_start && atom.span && !atom.space &&
            (atom.span->style.white_space == WhiteSpace::Pre ||
             atom.span->style.white_space == WhiteSpace::PreWrap) &&
            !atom.base.cells.empty() && whitespace(atom.base.cells.front().command.text)) {
            atom.legal = false;
        } else {
            at_line_start = false;
        }
    }
    // Suppress break opportunities inside white-space: nowrap runs;
    // emergency wrapping in the paragraph breaker still guarantees progress.
    // A picture or box between such runs does not end them.
    std::vector<char> together(p.atoms.size());
    for (std::size_t i = 0; i < p.atoms.size(); ++i)
        together[i] = !p.atoms[i].newline && (p.atoms[i].span ? p.atoms[i].span->style.white_space == WhiteSpace::Nowrap
                                                          : i && together[i - 1]);
    for (auto i = p.atoms.size(); i-- > 0;)
        if (!p.atoms[i].newline && !p.atoms[i].span && !together[i]) together[i] = i + 1 < p.atoms.size() && together[i + 1];
    for (std::size_t i = 0; i < p.atoms.size(); ++i) {
        if (!together[i]) continue;
        if (p.atoms[i].space || (i + 1 < p.atoms.size() && together[i + 1])) p.atoms[i].legal = false;
    }
    if (inside_marker && !p.atoms.empty()) p.atoms.front().legal = false;
    if (p.first_line && p.first_line->piece != FirstLineEnd::none) {
        // The line keeps the spaces and the break at its end.
        while (p.first_line_atoms && p.first_line_atoms < p.atoms.size() && p.atoms[p.first_line_atoms].space) ++p.first_line_atoms;
        if (p.first_line_atoms && p.first_line_atoms < p.atoms.size() && p.atoms[p.first_line_atoms].newline &&
            !p.atoms[p.first_line_atoms - 1].newline) ++p.first_line_atoms;
        if (!p.first_line_atoms || p.first_line_atoms >= p.atoms.size())
            throw std::invalid_argument("Invalid end of the first line");
        p.atoms[p.first_line_atoms - 1].legal = true;
    }
    // Keep the call with its preceding word or CJK character where
    // possible. A forced break still wins, and an overlong pair retains
    // the paragraph breaker's emergency opportunity on a narrow line.
    if (!links.empty()) {
        for (std::size_t i = 1; i < p.atoms.size(); ++i) {
            const auto& a = p.atoms[i];
            auto& previous = p.atoms[i - 1];
            if (!a.span || a.space || previous.newline || !previous.legal ||
                (previous.span && previous.span->node == a.span->node)) continue;
            // Words of the text that lead to a note are no mark of one.
            if (!a.base.cells.empty() && a.span->style.baseline_shift == 0 &&
                has_cjk_typographic_context(a.base.cells.front().command.text) &&
                !cjk_opening_spacing_boundary("\u3000", a.base.cells.front().command.text)) continue;
            auto link = links.find(a.span->node);
            if (link != links.end() && link->second.footnote) previous.legal = false;
        }
    }
}

// How narrow and how wide the text can be.
void ParagraphBuilder::measure_intrinsic(const Block& b, CellWidths& widths) {
    // Measure runs between allowed breaks and between explicit line
    // breaks. Intrinsic widths never build the paragraph candidate graph.
    double run = 0, line = 0, gap = 0;  // gap: spaces that only count before more text
    // Emergency wrapping can break words but cannot split a grapheme
    // or a ruby group. Measure the same isolated graphemes the
    // emergency path will shape, without pair kerning or ligatures.
    for (const auto& a : p.atoms) {
        // Images are compressible (CSS Sizing 3 §5.2.2), as in body
        // text: they scale to the line, so only margins are rigid.
        const auto* image = a.base.cells.empty() ? nullptr : a.base.cells.front().image;
        const float rigid = image ? image->margin.horizontal() + a.base.cells.front().lead + a.base.cells.front().trail
                                  : a.advance();
        if (!a.space && !a.newline && rigid > widths.indivisible) {
            if (image || !a.span || a.base.cells.size() != 1 || a.rtl || a.span->combine) {
                widths.indivisible = rigid;
            } else {
                const auto& token = a.base.cells.front().command.text;
                const auto clusters = grapheme_clusters(token, a.span->style.language);
                if (clusters.size() == 1) widths.indivisible = a.advance();
                else {
                    auto offset = a.offset;
                    for (const auto& part : clusters) {
                        const auto& style = a.span->style;
                        const int flags = static_cast<int>(a.orientation) | (static_cast<int>(style.transform) << 8);
                        const WidthKey key{style.font, style.size, style.language, style.orientation,
                                           b.language, b.rtl, flags, shaper.content(*a.span).substr(offset, part.size())};
                        auto hit = grapheme_widths.find(key);
                        float advance;
                        if (hit == grapheme_widths.end()) {
                            advance = shape(*a.span, part, offset, a.orientation).advance;
                            if (grapheme_widths.size() < width_cache_limit)
                                grapheme_widths.emplace(key, advance);
                        } else advance = hit->second;
                        widths.indivisible = std::max(widths.indivisible, advance);
                        offset += part.size();
                    }
                }
            }
        }
        if (a.space) gap += a.advance();
        else run += std::exchange(gap, 0);
        if (!a.inner.empty()) {
            const std::string_view token = a.base.cells.front().command.text;
            std::uint32_t start = 0;
            for (const auto at : a.inner) {
                run += shape(*a.span, token.substr(start, at - start), a.offset + start, a.orientation).advance;
                widths.minimum = std::max(widths.minimum, static_cast<float>(run));
                run = 0;
                start = at;
            }
            run += shape(*a.span, token.substr(start), a.offset + start, a.orientation).advance;
        } else if (!a.space) run += rigid;
        line += a.advance();
        widths.minimum = std::max(widths.minimum, static_cast<float>(run));
        widths.preferred = std::max(widths.preferred, static_cast<float>(line));
        if (a.legal) run = gap = 0;
        if (a.newline) line = 0;
    }
}

// A line may break where it could without the edges of inline boxes: an
// opening edge stays with what follows it, a closing one with what precedes.
void ParagraphBuilder::edge_breaks(const Block& b, const std::string& plain) {
    if (std::ranges::none_of(p.atoms, &Atom::edge)) return;
    std::string text;
    std::vector<std::size_t> ends;
    std::size_t from = 0;
    for (const auto& a : p.atoms) {
        if (!a.edge) text.append(plain, from, a.end - from);
        from = a.end;
        ends.push_back(text.size());
    }
    const auto allowed = compute_break_opportunities(text, b.language, b.line_break, b.word_break);
    for (std::size_t i = 0; i < p.atoms.size();) {
        // The atoms at one place in the text: one of its own, then edges.
        auto stop = i + 1;
        while (stop < p.atoms.size() && p.atoms[stop].edge) ++stop;
        auto last = stop - 1;  // the line may end after this one
        while (last > i && p.atoms[last].opening) --last;
        if (!(p.atoms[last].edge && p.atoms[last].opening))
            for (auto k = i; k < stop; ++k)
                if (!p.atoms[k].newline)
                    p.atoms[k].legal = k == last && (p.atoms[i].space || (ends[k] && allowed.at(ends[k] - 1)));
        i = stop;
    }
}

// Resolve levels in the complete paragraph. The physical order is queried
// again for the actual line once its two boundaries have been chosen.
// `meant` has the characters that the fonts show, `plain` those written.
void ParagraphBuilder::prepare_bidi(const Block& b, const std::string& plain, const std::string& meant,
                                    const std::vector<detail::ParagraphBidi::Control>& controls) {
    p.bidi.reset();
    if (plain.empty()) return;
    detail::ParagraphBidi analysis(meant, controls, b.rtl);
    const auto levels = analysis.logical_runs();
    const bool mixed = b.rtl || std::ranges::any_of(levels, &text::BidiRun::right_to_left);
    if (!mixed && controls.empty()) return;
    std::vector<Atom> resolved;
    resolved.reserve(p.atoms.size());
    std::size_t start = 0, run = 0, script = 0;
    const auto& scripts = analysis.scripts();
    // Letters do not join into or out of an isolate or embedding.
    std::size_t control = 0, scope = 0;
    const std::string_view whole = plain;
    for (auto& atom : p.atoms) {
        const auto end = atom.end;
        // Combined cells already resolved their own direction. The
        // paragraph contains placeholders, never shaping context for
        // the original digits (even inside a surrounding isolate).
        if (atom.newline || !atom.span || atom.space || atom.span->combine) {
            if (atom.space) {
                while (run < levels.size() && levels[run].source_end <= start) ++run;
                if (run < levels.size() && levels[run].right_to_left()) {
                    const auto& old = atom.base.cells.front();
                    auto space = shape(*atom.span, old.command.text, atom.offset, atom.orientation, true);
                    atom.base = {};
                    atom.base.add(std::move(space));
                }
            }
            resolved.push_back(std::move(atom));
        } else {
            const auto token = shaper.content(*atom.span).substr(atom.offset, end - start);
            for (auto at = start; at < end;) {
                while (run < levels.size() && levels[run].source_end <= at) ++run;
                while (script < scripts.size() && scripts[script].source_end <= at) ++script;
                if (run == levels.size() || levels[run].source_begin > at)
                    throw std::invalid_argument("Missing directional run");
                auto next = std::min<std::size_t>(end, levels[run].source_end);
                while (control < controls.size() && controls[control].offset <= at) scope = controls[control++].offset;
                const auto until = control < controls.size() ? controls[control].offset : plain.size();
                const auto tag = script < scripts.size() ? scripts[script].script_tag : 0;
                if (script < scripts.size()) next = std::min<std::size_t>(next, scripts[script].source_end);
                auto& segment = resolved.emplace_back();
                segment.span = atom.span;
                segment.offset = atom.offset + (at - start);
                segment.end = next;
                segment.orientation = atom.orientation;
                segment.rtl = levels[run].right_to_left();
                // CSS Writing Modes 3 §5.1: RTL scripts in vertical lines shape
                // horizontally with contextual joining and rotate sideways +90°.
                segment.orientation = (axes.vertical() && segment.rtl) ? Orientation::R : atom.orientation;
                segment.base.add(shape(*atom.span, token.substr(at - start, next - at),
                    segment.offset, segment.orientation, segment.rtl, tag,
                    whole.substr(scope, until - scope), static_cast<std::uint32_t>(at - scope)));
                at = next;
            }
        }
        start = end;
    }
    p.atoms = std::move(resolved);
    p.bidi = std::move(analysis);
}

// The places inside a word where a line may end, in order: those it has
// anyway (inner), and those that hyphenation adds.
std::vector<ParagraphBuilder::WordBreakAt> ParagraphBuilder::breaks(const Span& span, std::uint32_t offset, const std::string& word,
                                                  std::span<const std::uint32_t> inner) {
    std::vector<WordBreakAt> positions;
    const auto soft = word.find("\xc2\xad");
    if (span.style.hyphens == Hyphens::None) {
    } else if (soft != std::string::npos) {
        for (auto i = soft; i != std::string::npos; i = word.find("\xc2\xad", i + 2))
            if (i && i + 2 < word.size()) positions.push_back({static_cast<std::uint32_t>(i + 2), true});
    } else if (span.style.hyphens == Hyphens::Auto && !(shaper.small_capital(span, offset) && offset &&
                   static_cast<unsigned char>(shaper.content(span)[offset - 1]) > 0x40)) {
        // The patterns need a whole word, not the reduced rest of one.
        const auto hyphens = automatic_hyphen_breaks(word, span.style.language);
        for (std::size_t i = 0; i + 1 < hyphens.size(); ++i)
            if (hyphens[i]) positions.push_back({static_cast<std::uint32_t>(i + 1), true});
    }
    for (const auto at : inner) {
        if (span.style.hyphens == Hyphens::None && at >= 2 && word.compare(at - 2, 2, "\xc2\xad") == 0) continue;
        const auto it = std::ranges::lower_bound(positions, at, {}, &WordBreakAt::byte);
        if (it == positions.end() || it->byte != at) positions.insert(it, {at, false});
        else if (soft == std::string::npos) it->marked = false;
    }
    return positions;
}

// Only fall back to emergency grapheme wrapping if there is no path
// through the language's legal breakpoints. Reserve the work up front
// so later words cannot consume the budget needed to fit this word.
bool ParagraphBuilder::fits_in_parts(const Block& b, const Cell& cell, const Span& span, std::uint32_t offset, Orientation vo) {
    if (vo != Orientation::R) return false;
    const auto& word = cell.command.text;
    std::vector<std::uint32_t> inner;
    if (span.style.white_space != WhiteSpace::Nowrap) {
        const auto legal = compute_break_opportunities(word, b.language, b.line_break, b.word_break);
        for (std::uint32_t i = 0; i + 1 < word.size(); ++i) if (legal[i]) inner.push_back(i + 1);
    }
    const auto positions = breaks(span, offset, word, inner);
    if (positions.empty() || positions.size() > 32) return false;
    const auto cost = positions.size() * (positions.size() + 1) / 2;
    if (p.reserved_cuts + cost > cut_limit) return false;
    const auto mark_width = mark(span).advance;
    const auto source = std::string_view(word);
    std::size_t start = 0;
    for (const auto& [pos, marked] : positions) {
        if (shape(span, source.substr(start, pos - start), offset + start, vo).advance +
                (marked ? mark_width : 0) > p.measure + detail::line_rounding) return false;
        start = pos;
    }
    if (shape(span, source.substr(start), offset + start, vo).advance > p.measure + detail::line_rounding) return false;
    p.reserved_cuts += cost;
    return true;
}

void ParagraphBuilder::plan(const Block& b, bool retain) {
    std::vector<detail::ParagraphItem> items;
    items.reserve(p.atoms.size());
    std::size_t cuts = p.reserved_cuts;
    bool capped = false;
    for (const auto& a : p.atoms) {
        auto& item = items.emplace_back();
        item.width = a.advance();
        item.break_after = a.legal;
        item.space = a.space;
        item.mandatory = a.newline;
        if (!a.span || a.space || a.rtl || a.orientation != Orientation::R ||
            a.span->style.white_space == WhiteSpace::Nowrap) continue;
        const auto& word = a.base.cells.front().command.text;
        if (word.size() < 2) continue;
        const auto positions = breaks(*a.span, a.offset, word, a.inner);
        // A soft hyphen can end an element, and its word go on in the
        // next. That at the end of a styled first line has its mark.
        const bool styled_end = p.first_line && p.first_line->piece != FirstLineEnd::none && items.size() == p.first_line_atoms;
        if (a.legal && !styled_end && a.span->style.hyphens != Hyphens::None && word.ends_with("\xc2\xad"))
            item.tail = mark(*a.span).advance;
        if (positions.empty()) continue;
        const bool oversized = a.advance() > p.measure + detail::line_rounding;
        if (!oversized) {
            if (cuts + positions.size() > cut_limit) { capped = true; continue; }
            cuts += positions.size();
        }
        const auto hyphen = std::ranges::any_of(positions, &WordBreakAt::marked) ? mark(*a.span).advance : 0.f;
        const std::string_view source(word);
        for (const auto& [pos, marked] : positions) {
            const auto mark_width = marked ? hyphen : 0.f;
            const auto left = shape(*a.span, source.substr(0, pos), a.offset, a.orientation);
            const auto right = shape(*a.span, source.substr(pos), a.offset + pos, a.orientation);
            if (!oversized && (left.advance + mark_width > p.measure + detail::line_rounding ||
                               right.advance > p.measure + detail::line_rounding)) continue;
            detail::Discretionary cut{pos, left.advance, right.advance, mark_width, {}};
            if (oversized) {
                for (const auto& earlier : item.cuts) {
                    const auto part = source.substr(earlier.byte, pos - earlier.byte);
                    cut.internal.push_back(shape(*a.span, part, a.offset + earlier.byte,
                                                 a.orientation).advance + mark_width);
                }
            }
            item.cuts.push_back(std::move(cut));
        }
    }
    auto trims = punctuation(items);
    if (axes.vertical()) return select_lines(b, items, capped, trims);
    if (retain && !items.empty() && items.size() <= ReflowInput::limit) {
        // Count actual cells as a ruby group may own many more than
        // one. Larger inputs simply use the normal preparation path.
        std::size_t cells = 0;
        for (const auto& a : p.atoms) cells += a.base.cells.size() + a.annotation.cells.size();
        if (cells <= ReflowInput::limit) {
            p.reflow = std::make_unique<ReflowInput>(ReflowInput{
                &b, p.shaped - p.paragraph_start, capped, p.atoms, std::move(items), std::move(trims)});
            return select_lines(b, p.reflow->items, capped, p.reflow->trims);
        }
    }
    select_lines(b, items, capped, trims);
}

// Offer the font's actual OpenType half-width punctuation metrics (vhal in
// vertical, halt in horizontal) to both line breakers. Never crop, translate
// or scale a glyph to imitate a missing feature.
PunctuationTrims ParagraphBuilder::punctuation(std::span<detail::ParagraphItem> items) {
    PunctuationTrims result;
    for (std::size_t i = 1; i < p.atoms.size(); ++i) {
        const auto over = [&](const Atom& ruby, const Atom& text) {
            if (!ruby.ruby || !ruby.ruby->ruby_overhang || text.ruby || !text.span || text.space || text.newline ||
                ruby.base.cells.empty() || text.base.cells.size() != 1 ||
                text.base.cells.front().size > ruby.base.size ||
                !has_cjk_typographic_context(text.base.cells.front().command.text)) return 0.f;
            return std::max(0.f, std::min((ruby.annotation.advance - ruby.base.advance) / 2, ruby.annotation.size / 2));
        };
        const float before = over(p.atoms[i], p.atoms[i - 1]), after = over(p.atoms[i - 1], p.atoms[i]);
        // Not farther than over the whole character.
        const float join = std::min({before + after, float(items[i - 1].width), float(items[i].width)});
        if (!(join > 0)) continue;
        items[i].join_before = join;
        result.overhangs.push_back({i, before > 0 ? i : i - 1, join});
    }
    const bool vert = axes.vertical();
    const auto expected_axis = vert ? TextAxis::VerticalUpright : TextAxis::Horizontal;
    const std::uint32_t feature = vert ? vhal : halt;
    const std::uint32_t prop_feature = vert ? 0x7670616c : 0x70616c74; // vpal / palt
    const auto eligible = [expected_axis](const Atom& a) {
        return a.span && !a.span->style.space_all && !a.space && !a.ruby && !a.rtl &&
            a.base.cells.size() == 1 &&
            a.base.cells.front().command.text_axis == expected_axis;
    };
    // The same glyphs in half the width, if the font has them.
    const auto half = [&](std::size_t index) -> std::optional<Cell> {
        const auto& a = p.atoms[index];
        const auto& font = shaper.definition(a.span->style.font);
        if (font.letter_spacing || std::ranges::any_of(font.features, [feature, prop_feature](const auto& f) {
            return f.tag == feature || f.tag == prop_feature;
        })) return std::nullopt;
        const auto& original = a.base.cells.front().command;
        auto alt = shape(*a.span, original.text, a.offset, a.orientation, false, 0, {}, 0, feature);
        const auto reduction = double(a.advance()) - alt.advance;
        if (!(alt.advance > 0 && reduction > 0) || alt.command.text_axis != original.text_axis ||
            !std::ranges::equal(original.shaped_text->runs, alt.command.shaped_text->runs,
                [](const auto& x, const auto& y) {
                    return std::ranges::equal(x.glyphs, y.glyphs, {},
                        &PositionedGlyph::id, &PositionedGlyph::id);
                })) return std::nullopt;
        return alt;
    };
    for (std::size_t i = 1; i < p.atoms.size(); ++i) {
        if (!vert && eligible(p.atoms[i]) && !p.atoms[i - 1].newline &&
            cjk_opening_spacing_boundary("\u3000", p.atoms[i].base.cells.front().command.text)) {
            if (auto alt = half(i)) {
                items[i].lead = double(p.atoms[i].advance()) - alt->advance;
                result.starts.emplace_back(i, std::move(*alt));
            }
        }
        if (!eligible(p.atoms[i - 1])) continue;
        const auto& before = p.atoms[i - 1].base.cells.front().command.text;
        if (!p.atoms[i].newline && cjk_line_end_spacing_boundary(before)) {
            if (auto alt = half(i - 1)) {
                items[i - 1].hang = double(p.atoms[i - 1].advance()) - alt->advance;
                result.ends.emplace_back(i - 1, std::move(*alt));
            }
        }
        if (!eligible(p.atoms[i])) continue;
        if (!items[i].cuts.empty() || !items[i - 1].cuts.empty()) continue;
        const auto& after = p.atoms[i].base.cells.front().command.text;
        std::size_t index;
        if (cjk_opening_spacing_boundary(before, after)) index = i;
        else if (cjk_closing_spacing_boundary(before, after, false)) index = i - 1;
        else continue;
        if (!result.joins.empty() && result.joins.back().index == index) continue;
        auto alt = half(index);
        if (!alt) continue;
        const auto reduction = double(p.atoms[index].advance()) - alt->advance;
        if (!(reduction <= items[i - 1].width && reduction <= items[i].width)) continue;
        items[i].join_before = reduction;
        result.joins.push_back({i, index, std::move(*alt)});
    }
    return result;
}

void ParagraphBuilder::select_lines(const Block& b, std::span<const detail::ParagraphItem> items, bool capped,
                                    const PunctuationTrims& trims) {
    // A first line of its own style has been broken already.
    const detail::LineEnd styled_end{p.first_line_atoms, 0, false};
    const bool styled = p.first_line && p.first_line->piece != FirstLineEnd::none;
    if (styled && p.frozen && p.frozen->front() != styled_end)
        throw std::invalid_argument("Invalid end of the first line");
    const auto confirmed_ends = p.frozen ? std::span<const detail::LineEnd>(*p.frozen)
        : styled ? std::span(&styled_end, 1) : std::span<const detail::LineEnd>{};
    auto measures = std::span<const float>(p.measures);
    if (styled && !p.frozen && !measures.empty()) measures = measures.subspan(1);
    auto planned = detail::plan_lines(items,
        {p.measure, first_indent(b, p.measure, options), b.justify,
         capped ? ParagraphStrategy::Greedy : options.paragraph, measures,
         confirmed_ends,
         text_limit(b, text_room, options)},
        [&] { platform.check_cancelled(); });
    // Lines of about equal length: the narrowest that need no more lines.
    if (b.balance && !capped && !p.frozen && !styled && measures.empty() &&
        planned.lines.size() > 1 && planned.lines.size() <= 6) {
        const auto divided = [](const detail::LinePlan& plan) {
            return std::ranges::count_if(plan.lines, [](const auto& line) { return line.byte != 0; });
        };
        const auto whole = divided(planned);
        const auto count = planned.lines.size();
        float narrow = p.measure / 2, wide = p.measure;
        for (int i = 0; i < 10 && wide - narrow > 1; ++i) {
            const float middle = (narrow + wide) / 2;
            auto trial = detail::plan_lines(items, {middle, first_indent(b, p.measure, options), b.justify, options.paragraph, {}, {},
                                                    std::max(p.measure, text_limit(b, text_room, options))},
                                            [&] { platform.check_cancelled(); });
            if (trial.lines.size() == count && divided(trial) <= whole) {
                planned = std::move(trial);
                wide = middle;
            } else narrow = middle;
        }
    }
    if (capped) planned.stats.fallback = ParagraphFallback::BreakpointLimit;
    p.first_line_mark = !planned.lines.empty() && planned.lines.front().mark;
    auto end = planned.lines.begin();
    for (const auto& adjustment : trims.joins) {
        while (end != planned.lines.end() && end->next < adjustment.boundary) ++end;
        if (end != planned.lines.end() && end->next == adjustment.boundary && !end->byte) continue;
        auto& row = p.atoms[adjustment.index].base;
        row.advance = adjustment.alternate.advance;
        row.cells.front() = adjustment.alternate;
    }
    end = planned.lines.begin();
    for (const auto& [boundary, index, amount] : trims.overhangs) {
        while (end != planned.lines.end() && end->next < boundary) ++end;
        if (end != planned.lines.end() && end->next == boundary && !end->byte) continue;
        (index == boundary ? p.atoms[index].hang_start : p.atoms[index].hang_end) = amount;
    }
    end = planned.lines.begin();
    for (const auto& [index, narrow] : trims.starts) {
        while (end != planned.lines.end() && end->next < index) ++end;
        if (end == planned.lines.end()) break;
        if (end->next != index || end->byte) continue;
        p.atoms[index].base.advance = narrow.advance;
        p.atoms[index].base.cells.front() = narrow;
    }
    end = planned.lines.begin();
    for (const auto& [index, narrow] : trims.ends) {
        // The mark ends its line, except for a space nobody sees.
        const auto after = index + 1 < p.atoms.size() && p.atoms[index + 1].space ? index + 2 : index + 1;
        while (end != planned.lines.end() && end->next < index + 1) ++end;
        if (end == planned.lines.end() || end->byte || end->next > after || end->next == p.atoms.size()) continue;
        const auto line = static_cast<std::size_t>(end - planned.lines.begin());
        const auto confirmed = confirmed_ends.size();
        float width = line >= confirmed && line - confirmed < measures.size() ? measures[line - confirmed] : p.measure;
        if (!line) width -= first_indent(b, p.measure, options);
        const auto first = line ? planned.lines[line - 1].next : 0;
        double used = 0;
        for (auto i = first; i <= index; ++i) used += p.atoms[i].advance();
        if (line && planned.lines[line - 1].byte)
            used -= shape(*p.atoms[first].span, std::string_view(p.atoms[first].base.cells.front().command.text)
                .substr(0, planned.lines[line - 1].byte), p.atoms[first].offset, p.atoms[first].orientation).advance;
        if (used <= width) continue;
        auto& row = p.atoms[index].base;
        row.advance = narrow.advance;
        row.cells.front() = narrow;
    }
    // Discard all unchosen alternatives. Shape the selected fragments once
    // more with exactly their final boundaries. Unbroken words keep their
    // original full-word kerning and ligatures.
    std::vector<Atom> selected;
    selected.reserve(p.atoms.size() + planned.stats.hyphens);
    std::size_t previous = 0;
    std::uint32_t consumed = 0;
    for (const auto& line : planned.lines) {
        if (previous < line.next) consumed = 0;
        while (previous < line.next) selected.push_back(std::move(p.atoms[previous++]));
        if (line.mark && !line.byte) selected.back().base.add(mark(*selected.back().span));
        if (line.byte) {
            const auto length = line.byte - consumed;
            consumed = line.byte;
            auto& a = p.atoms.at(line.next);
            const auto token = std::string_view(a.base.cells.front().command.text);
            auto& prefix = selected.emplace_back();
            prefix.span = a.span;
            prefix.offset = a.offset;
            prefix.end = a.end - token.size() + length;
            prefix.base.add(shape(*a.span, token.substr(0, length), a.offset, a.orientation));
            if (line.mark) prefix.base.add(mark(*a.span));
            a.offset += length;
            auto suffix = shape(*a.span, token.substr(length), a.offset, a.orientation);
            a.base = {};
            a.base.add(std::move(suffix));
        }
        selected.back().line_end = true;
    }
    if (previous != p.atoms.size()) throw std::logic_error("Incomplete paragraph plan");
    p.atoms = std::move(selected);
    add_emphasis();
    p.frame_parts.reset();
    p.confirmed_lines = p.frozen ? p.frozen->size() : 0;
    p.lines.clear();
    p.lines.reserve(planned.lines.size());
    LineMetrics metrics{0, 0, 0, b.leading};
    for (auto i = std::size_t{0}; i < p.atoms.size(); ++i) {
        const auto& a = p.atoms[i];
        metrics.base = std::max(metrics.base, a.base.size);
        metrics.extent = std::max(metrics.extent, a.base.leading);
        for (const auto& cell : a.base.cells) {
            if (cell.image || line_object(cell)) { metrics.has_image = true; continue; }
            if (cell.math || cell.inline_box) metrics.has_math = true;
            // Text of another size or font than the paragraph's strut
            // needs the shared baseline, not a box centred in the line.
            if (cell.baseline_shift != 0.f || cell.rise > 0 || a.edge ||
                (!axes.vertical() && cell.command.shaped_text &&
                 (std::abs(cell.size - b.ascent - b.descent) > .01f || std::abs(cell.ascent - b.ascent) > .01f)))
                metrics.has_shift = true;
            // Negative for sup { line-height: 0 }, which must not grow the line.
            const auto half_leading = !axes.vertical() && cell.command.shaped_text ?
                (cell.leading - cell.size) / 2 : std::max(0.f, (cell.leading - cell.size) / 2);
            const auto ascent = axes.vertical() ? cell.size / 2 : cell.ascent;
            const float above = ascent + half_leading, below = cell.size - ascent + half_leading;
            metrics.above = std::max(metrics.above, (cell.rise > 0 ? std::max(above, cell.rise) : above) + cell.baseline_shift);
            metrics.below = std::max(metrics.below, (cell.rise > 0 ? std::max(below, cell.fall) : below) - cell.baseline_shift);
        }
        if (a.line_end) {
            metrics.end = i + 1;
            if (metrics.has_image) fit_inline_images(b, metrics);
            else if (metrics.has_math || metrics.has_shift) {
                if (axes.vertical()) {
                    metrics.baseline = std::max(metrics.above, b.leading / 2);
                    metrics.base = metrics.baseline + std::max(metrics.below, b.leading / 2);
                } else {
                    // Give inline formulae, superscripts/subscripts and ordinary words
                    // one baseline. Preserve the paragraph strut on every line.
                    const auto half = (b.leading - b.ascent - b.descent) / 2;
                    metrics.baseline = std::max(metrics.above, b.ascent + half);
                    metrics.base = metrics.baseline + std::max(metrics.below, b.descent + half);
                }
            }
            // Plain text overlaps where its line height is smaller.
            if (metrics.baseline || axes.vertical()) metrics.extent = std::max(metrics.extent, metrics.base);
            metrics.lead = (metrics.extent - metrics.base) / 2;
            // Annotations use the empty space of the line first.
            float before = 0, after = 0;
            for (auto n = metrics.begin; n < metrics.end; ++n) {
                if (p.atoms[n].annotation.cells.empty()) continue;
                const auto [top, bottom] = base_extent(axes, p.atoms[n], metrics.base, metrics.baseline);
                if (noted_before(axes, p.atoms[n])) {
                    before = std::max(before, p.atoms[n].annotation.size - metrics.lead - top);
                    continue;
                }
                // Below, with the space its face has under the em box.
                float below = 0;
                if (!axes.vertical()) for (const auto& cell : p.atoms[n].annotation.cells)
                    if (const auto& text = cell.command.shaped_text; text && text->em_ascent > 0)
                        below = std::max(below, text->descent + text->em_ascent - cell.size);
                after = std::max(after, p.atoms[n].annotation.size + below - metrics.extent + metrics.lead + bottom);
            }
            // The first line's annotation may stand in the padding above it.
            if (!metrics.begin && !axes.vertical()) before = std::max(0.f, before - std::max(0.f, b.pad_top - b.top_rule.size));
            else if (before > 0 && options.continuous && !axes.vertical() && !p.lines.empty()) {
                // Any other's in the empty space under the line above.
                const auto& last = p.lines.back();
                float bottom = 0, under = 0;
                for (auto n = last.begin; n < last.end; ++n) {
                    const float low = base_extent(axes, p.atoms[n], last.base, last.baseline).second;
                    bottom = std::max(bottom, low);
                    if (!p.atoms[n].annotation.cells.empty() && !noted_before(axes, p.atoms[n]))
                        under = std::max(under, low + p.atoms[n].annotation.size);
                }
                metrics.reach = std::clamp(last.extent - last.lead - std::max(bottom, under), 0.f, before);
                before -= metrics.reach;
            }
            metrics.lead += before;
            metrics.extent += before + after;
            p.lines.push_back(metrics);
            metrics = {i + 1, 0, 0, b.leading};
        }
    }
    if (keeps_ends) p.chosen = std::move(planned.lines);
    if (options.paragraph_ready) options.paragraph_ready(b.ordinal, planned.stats);
}

// A baseline-aligned image needs room below it for the text descent.
// A middle-aligned image may instead be limited by a taller neighbor
// above the baseline. Fit all image ascents and descents together,
// keeping typographic measures and margins fixed.
void ParagraphBuilder::fit_inline_images(const Block& b, LineMetrics& line) {
    const auto half = (b.leading - b.ascent - b.descent) / 2;
    const auto above = std::max(line.above, axes.vertical() ? b.leading / 2 : b.ascent + half);
    const auto below = std::max(line.below, axes.vertical() ? b.leading / 2 : b.descent + half);
    float annotated = 0;
    for (auto n = line.begin; n < line.end; ++n) annotated = std::max(annotated, p.atoms[n].annotation.size);
    const auto extent = [&](float scale) {
        float up = above, down = below;
        for (auto n = line.begin; n < line.end; ++n) {
            const auto& cells = p.atoms[n].base.cells;
            if (cells.empty() || !cells.front().image || line_object(cells.front())) continue;
            const auto& cell = cells.front();
            const auto height = cell.command.box.height * scale + cell.image->margin.vertical();
            const auto ascent = image_ascent(b, *cell.image, height);
            up = std::max(up, ascent);
            down = std::max(down, height - ascent);
        }
        // They make a line taller only where it is less high than they are.
        for (auto n = line.begin; n < line.end; ++n) for (const auto& cell : p.atoms[n].base.cells)
            if (const auto* at = line_object(cell)) {
                const auto height = cell.image ? cell.command.box.height * scale + cell.image->margin.vertical() : cell.size;
                if (at->align == detail::ImageAlign::Top) down = std::max(down, height - up);
                else up = std::max(up, height - down);
            }
        line.baseline = up;
        line.base = up + down;
        return line.base + annotated;
    };
    const auto settle = [&] {
        for (auto n = line.begin; n < line.end; ++n) for (auto& cell : p.atoms[n].base.cells)
            if (const auto* at = line_object(cell))
                cell.ascent = at->align == detail::ImageAlign::Top ? line.baseline : cell.size - (line.base - line.baseline);
    };
    const auto most = std::min(page_limit(axes, options), line_room);
    if (extent(1) <= most) return settle();
    float lo = 0, hi = 1;
    while (true) {
        const auto mid = std::midpoint(lo, hi);
        if (mid == lo || mid == hi) break;
        if (extent(mid) <= most) lo = mid;
        else hi = mid;
    }
    if (lo == 0) throw Unplaceable("Inline image and text exceed page");
    extent(lo);
    for (auto n = line.begin; n < line.end; ++n) {
        auto& row = p.atoms[n].base;
        if (row.cells.empty() || !row.cells.front().image) continue;
        auto& cell = row.cells.front();
        cell.command.box.width *= lo;
        cell.command.box.height *= lo;
        row.size = cell.size = cell.command.box.height + cell.image->margin.vertical();
        row.advance = cell.advance = cell.command.box.width + cell.image->margin.horizontal() + cell.lead + cell.trail;
        cell.ascent = image_ascent(b, *cell.image, cell.size);
    }
    settle();
}

// What stands at the top or bottom of its line, not on the baseline.
const detail::InlineAlign* ParagraphBuilder::line_object(const Cell& cell) const {
    if (axes.vertical()) return nullptr;
    const detail::InlineAlign* at = cell.image ? cell.image : cell.inline_box ? &cell.inline_box->box->line : nullptr;
    return at && at->on_line() ? at : nullptr;
}

// One mark over or under each character, in half its size (CSS Text
// Decoration). Marks take room across the line, never along it.
void ParagraphBuilder::add_emphasis() {
    for (auto& a : p.atoms) {
        if (!a.span || a.space || a.newline || a.ruby || a.base.cells.empty() || !a.span->style.emphasis ||
            a.span->style.hidden)
            continue;
        const auto& emphasis = *a.span->style.emphasis;
        auto style = a.span->style;
        style.font = emphasis.font;
        style.color = emphasis.color;
        style.size /= 2;
        style.leading = 0;
        style.background = 0;
        style.baseline_shift = 0;
        style.decorations = nullptr;
        style.emphasis = nullptr;
        style.frame = nullptr;
        style.transform = TextTransform::None;
        a.annotation = {};
        for (const auto& cluster : grapheme_clusters(a.base.cells.front().command.text, style.language)) {
            if (whitespace(cluster)) continue;
            auto cell = shape({0, 0, 0, style}, emphasis.mark, 0, axes.vertical() ? Orientation::U : Orientation::R);
            cell.command.source_end = 0;
            cell.command.text_paint_order = TextPaintOrder::Emphasis;
            a.annotation.add(std::move(cell));
        }
        a.marks = !a.annotation.cells.empty();
        a.marks_under = a.marks && emphasis.under;
    }
}

} // namespace bookcore::html::typeset
