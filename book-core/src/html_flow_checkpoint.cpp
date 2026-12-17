#include "html_flow_checkpoint.h"
#include <stdexcept>

namespace bookcore::html::flow {

CheckpointPrefixReport validate_checkpoint_prefix(Scene& prefix,
                                                  const CheckpointPrefixContext& ctx) {
    if (prefix.footnotes_in_flow != ctx.live_scene.footnotes_in_flow ||
        prefix.width != ctx.axes.width || prefix.height != ctx.axes.height * ctx.pages ||
        prefix.fonts.size() != ctx.live_scene.fonts.size() ||
        prefix.fragmentation_breaks.size() != ctx.pages + 1)
        throw std::invalid_argument("Invalid flow checkpoint boundary");

    const auto& start = prefix.fragmentation_breaks.front();
    if (start.y != 0 || start.page_side != ctx.opening ||
        start.rule != (ctx.opening == FragmentationPageSide::Any
                           ? FragmentationRule::Allow
                           : FragmentationRule::Force) ||
        prefix.fragmentation_breaks.back().page_side != ctx.next_side)
        throw std::invalid_argument("Invalid flow checkpoint page side");

    for (std::size_t i = 1; i <= ctx.pages; ++i) {
        const auto& point = prefix.fragmentation_breaks[i];
        if (point.rule != FragmentationRule::Force || point.y != ctx.axes.height * i)
            throw std::invalid_argument("Invalid flow checkpoint slots");
    }

    auto track = ctx.axes;
    std::size_t command = 0;
    for (const auto& part : prefix.flow_fragments) {
        if (part.column >= track.columns || part.page >= ctx.pages ||
            part.vertical != track.vertical() ||
            part.command_begin < command || part.command_begin >= part.command_end ||
            part.command_end > prefix.commands.size())
            throw std::invalid_argument("Invalid flow checkpoint column");
        track.column = part.column;
        const auto bounds = track.map(0, 0, track.inline_size(), track.block_size(),
                                      part.page * track.height);
        if (part.bounds.x != bounds.x || part.bounds.y != bounds.y ||
            part.bounds.width != bounds.width || part.bounds.height != bounds.height)
            throw std::invalid_argument("Flow checkpoint column geometry changed");
        while (command < part.command_begin)
            if (prefix.commands[command++].kind != CommandKind::Fill)
                throw std::invalid_argument("Flow checkpoint command lost its column");
        command = part.command_end;
    }
    while (command < prefix.commands.size())
        if (prefix.commands[command++].kind != CommandKind::Fill)
            throw std::invalid_argument("Missing flow checkpoint column");

    std::unordered_map<std::uint32_t, std::uint32_t> handles;
    for (std::size_t i = 0; i < prefix.fonts.size(); ++i) {
        const auto& a = prefix.fonts[i];
        const auto& b = ctx.live_scene.fonts[i];
        if (a.families != b.families || a.size != b.size || a.weight != b.weight ||
            a.italic != b.italic || a.features != b.features || a.letter_spacing != b.letter_spacing)
            throw std::invalid_argument("Flow font style changed");
        handles.emplace(a.id, b.id);
    }

    CheckpointPrefixReport report;
    std::unordered_set<std::string_view> header_text;
    std::unordered_set<std::uint32_t> signs;
    for (const auto& formula : prefix.math) {
        for (const auto& item : formula.nodes) {
            if (item.role == MathRole::Root || item.role == MathRole::SquareRoot)
                signs.insert(item.command_begin);
        }
    }

    for (auto& c : prefix.commands) {
        if (ctx.header_nodes.contains(c.text_node)) header_text.insert(c.text);
        if ((c.kind == CommandKind::Fill || c.kind == CommandKind::TextDecoration) && !c.text_node)
            continue;
        if (c.kind == CommandKind::FillPath && !c.text_node &&
            signs.contains(static_cast<std::uint32_t>(&c - prefix.commands.data())))
            continue;
        if ((c.kind == CommandKind::Image || c.kind == CommandKind::Svg) &&
            !c.text_node && ctx.image_sources.contains(c.text))
            continue;
        if (c.kind == CommandKind::Text && !c.text_node &&
            (c.text == "\u2010" || c.text == "-" || header_text.contains(c.text) ||
             ctx.marker_texts.contains(c.text) ||
             (c.text == "\u221a" && signs.contains(static_cast<std::uint32_t>(&c - prefix.commands.data()))))) {
            c.font = handles.at(c.font);
            continue;
        }
        if (c.kind != CommandKind::Text || !ctx.nodes.contains(c.text_node) ||
            ctx.hidden_nodes.contains(c.text_node) ||
            c.source_end > ctx.nodes.at(c.text_node)->text.size() ||
            ctx.nodes.at(c.text_node)->text.compare(c.source_begin, c.source_end - c.source_begin, c.text))
            throw std::invalid_argument("Invalid flow source range");
        auto& previous = report.consumed[c.text_node];
        if (c.source_begin < previous ||
            !whitespace(std::string_view(ctx.nodes.at(c.text_node)->text)
                            .substr(previous, c.source_begin - previous)))
            throw std::invalid_argument("Missing or duplicated bytes in flow checkpoint");
        previous = c.source_end;
        c.font = handles.at(c.font);
    }

    for (const auto& a : prefix.anchors) report.anchors.insert(a.id);
    for (const auto& link : prefix.links) {
        report.link_bytes += link.href.size();
        if (report.link_bytes > ctx.max_link_bytes)
            throw std::invalid_argument("Excess flow link data");
    }
    return report;
}

} // namespace bookcore::html::flow
