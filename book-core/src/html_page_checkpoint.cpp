#include "html_page_checkpoint.h"
#include <cctype>
#include <stdexcept>

namespace bookcore::html::typeset {

namespace {
// Painted text equals its source, up to the case mapping of
// text-transform and small capitals, which keeps the bytes of every letter.
bool painted_from(std::string_view source, std::string_view painted) {
    if (source.size() != painted.size()) return false;
    for (std::size_t i = 0, size = 1, other = 1; i < source.size(); i += size) {
        const auto a = typeset::short_scalar(source, i, size), b = typeset::short_scalar(painted, i, other);
        if (size != other) return false;
        if (source.substr(i, size) != painted.substr(i, size) &&
            (!a || !b || typeset::other_case(a, true) != typeset::other_case(b, true))) return false;
    }
    return true;
}
} // namespace

CheckpointPrefixReport validate_checkpoint_prefix(Scene& prefix,
                                                  const CheckpointPrefixContext& ctx) {
    if (prefix.footnotes_in_flow != ctx.live_scene.footnotes_in_flow ||
        prefix.width != ctx.axes.width || prefix.height != ctx.axes.height * ctx.pages ||
        prefix.fonts.size() != ctx.live_scene.fonts.size() ||
        prefix.fragmentation_breaks.size() != ctx.pages + 1)
        throw std::invalid_argument("Invalid layout checkpoint boundary");

    const auto& start = prefix.fragmentation_breaks.front();
    if (start.y != 0 || start.page_side != ctx.opening ||
        start.rule != (ctx.opening == FragmentationPageSide::Any
                           ? FragmentationRule::Allow
                           : FragmentationRule::Force) ||
        prefix.fragmentation_breaks.back().page_side != ctx.next_side)
        throw std::invalid_argument("Invalid layout checkpoint page side");

    for (std::size_t i = 1; i <= ctx.pages; ++i) {
        const auto& point = prefix.fragmentation_breaks[i];
        if (point.rule != FragmentationRule::Force || point.y != ctx.axes.height * i)
            throw std::invalid_argument("Invalid layout checkpoint slots");
    }

    // Page paint outside the columns: the page colour and, since M3 A, the
    // canvas background image layers (clip, tiles or gradients, restore).
    const auto page_paint = [&](const Command& c) {
        if (c.kind == CommandKind::Fill) return true;
        if (c.text_node) return false;
        if (c.kind == CommandKind::Clip || c.kind == CommandKind::Restore) return c.text.empty();
        if (c.kind == CommandKind::Image) return ctx.image_sources.contains(c.text);
        return (c.kind == CommandKind::LinearGradient || c.kind == CommandKind::RadialGradient ||
                c.kind == CommandKind::ConicGradient) && c.gradient && c.text.empty();
    };
    auto track = ctx.axes;
    std::size_t command = 0;
    for (const auto& part : prefix.column_fragments) {
        if (part.column >= track.columns || part.page >= ctx.pages ||
            part.vertical != track.vertical() ||
            part.command_begin < command || part.command_begin >= part.command_end ||
            part.command_end > prefix.commands.size())
            throw std::invalid_argument("Invalid layout checkpoint column");
        track.column = part.column;
        const auto bounds = track.map(0, 0, track.inline_size(), track.block_size(),
                                      part.page * track.height);
        if (part.bounds.x != bounds.x || part.bounds.y != bounds.y ||
            part.bounds.width != bounds.width || part.bounds.height != bounds.height)
            throw std::invalid_argument("Checkpoint column geometry changed");
        while (command < part.command_begin)
            if (!page_paint(prefix.commands[command++]))
                throw std::invalid_argument("Checkpoint command lost its column");
        command = part.command_end;
    }
    while (command < prefix.commands.size())
        if (!page_paint(prefix.commands[command++]))
            throw std::invalid_argument("Missing layout checkpoint column");

    std::unordered_map<std::uint32_t, std::uint32_t> handles;
    for (std::size_t i = 0; i < prefix.fonts.size(); ++i) {
        const auto& a = prefix.fonts[i];
        const auto& b = ctx.live_scene.fonts[i];
        if (a.families != b.families || a.size != b.size || a.weight != b.weight ||
            a.italic != b.italic || a.features != b.features || a.letter_spacing != b.letter_spacing)
            throw std::invalid_argument("Font style changed");
        handles.emplace(a.id, b.id);
    }

    CheckpointPrefixReport report;
    std::unordered_set<std::string_view> header_text;
    std::unordered_set<std::uint32_t> signs;
    for (const auto& formula : prefix.math) {
        for (std::size_t i = 0; i < formula.nodes.size(); ++i) {
            const auto& item = formula.nodes[i];
            if (item.role == MathRole::Root || item.role == MathRole::SquareRoot)
                signs.insert(item.command_begin);
            if (item.role != MathRole::Fenced) continue;
            const auto end = i + 1 < formula.nodes.size() ?
                std::min(item.command_end, formula.nodes[i + 1].command_begin) : item.command_end;
            for (auto c = item.command_begin; c < end; ++c) signs.insert(c);
        }
    }

    // The texts of the stretch of text commands a shadow stands in.
    std::unordered_set<std::string> shadowed;
    std::size_t shadowed_end = 0;
    for (auto& c : prefix.commands) {
        if (ctx.header_nodes.contains(c.text_node)) header_text.insert(c.text);
        if ((c.kind == CommandKind::Fill || c.kind == CommandKind::TextDecoration ||
             c.kind == CommandKind::TextDecorationShadow) && !c.text_node)
            continue;
        // Radical signs, and the borders of rounded boxes (M3 D).
        if (c.kind == CommandKind::FillPath && !c.text_node &&
            (c.text.empty() || signs.contains(static_cast<std::uint32_t>(&c - prefix.commands.data()))))
            continue;
        if ((c.kind == CommandKind::Image || c.kind == CommandKind::Svg || c.kind == CommandKind::ImageSlice) &&
            !c.text_node && ctx.image_sources.contains(c.text))
            continue;
        // A text shadow (M3 A) is a nodeless copy of a text of its line,
        // all of which is painted above all shadows.
        if (c.kind == CommandKind::TextShadow && !c.text_node) {
            const auto at = static_cast<std::size_t>(&c - prefix.commands.data());
            if (at >= shadowed_end) {
                shadowed.clear();
                for (shadowed_end = at; shadowed_end < prefix.commands.size(); ++shadowed_end) {
                    const auto& next = prefix.commands[shadowed_end];
                    if (next.kind == CommandKind::Text) shadowed.insert(next.text);
                    else if (next.kind != CommandKind::TextShadow && next.kind != CommandKind::TextDecoration &&
                             next.kind != CommandKind::TextDecorationShadow) break;
                }
            }
            if (shadowed.contains(c.text)) {
                c.font = handles.at(c.font);
                continue;
            }
        }
        // Background layers and styled rules (M3 A): clips around them,
        // gradient tiles and dotted or dashed strokes; media control buttons.
        if (!c.text_node && c.text.empty() &&
            (c.kind == CommandKind::Clip || c.kind == CommandKind::Restore || c.kind == CommandKind::StrokePath ||
             c.kind == CommandKind::OpacityBegin || c.kind == CommandKind::OpacityEnd ||
             c.kind == CommandKind::Ellipse || c.kind == CommandKind::ClipPath || c.kind == CommandKind::BoxShadow ||
             ((c.kind == CommandKind::LinearGradient || c.kind == CommandKind::RadialGradient ||
               c.kind == CommandKind::ConicGradient) && c.gradient)))
            continue;
        if (c.kind == CommandKind::TextShadow && !c.text_node) {
            c.font = handles.at(c.font);
            continue;
        }
        if (c.kind == CommandKind::Text && !c.text_node &&
            (c.text == "\u2010" || c.text == "-" || header_text.contains(c.text) ||
             ctx.marker_texts.contains(c.text) ||
             (!c.text.empty() && c.text.find('\0') == std::string::npos &&
              ctx.generated_corpus.find(c.text) != std::string::npos) ||
             (!c.text.empty() && signs.contains(static_cast<std::uint32_t>(&c - prefix.commands.data()))))) {
            c.font = handles.at(c.font);
            continue;
        }
        if (c.kind != CommandKind::Text || !ctx.nodes.contains(c.text_node) ||
            ctx.hidden_nodes.contains(c.text_node) ||
            c.source_end > ctx.nodes.at(c.text_node)->text.size() ||
            !painted_from(std::string_view(ctx.nodes.at(c.text_node)->text)
                              .substr(c.source_begin, c.source_end - c.source_begin), c.text))
            throw std::invalid_argument("Invalid source range");
        auto& previous = report.consumed[c.text_node];
        if (c.source_begin < previous ||
            (!ctx.partly_hidden.contains(c.text_node) &&
             !whitespace(std::string_view(ctx.nodes.at(c.text_node)->text)
                             .substr(previous, c.source_begin - previous))))
            throw std::invalid_argument("Missing or duplicated bytes in layout checkpoint");
        previous = c.source_end;
        c.font = handles.at(c.font);
    }

    for (const auto& a : prefix.anchors) report.anchors.insert(a.id);
    for (const auto& link : prefix.links) {
        report.link_bytes += link.href.size();
        if (report.link_bytes > ctx.max_link_bytes)
            throw std::invalid_argument("Excess link data");
    }
    return report;
}

} // namespace bookcore::html::typeset
