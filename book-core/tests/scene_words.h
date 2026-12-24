#pragma once

// Neighbouring words of a line are painted by one command. Tests that ask
// where a word stands look at the scene with every word and every space in a
// command of its own, placed by the glyphs of the shared one.
#include "book/core/html_document.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace bookcore::html::test {

inline std::vector<Command> words_of(const Command& c) {
    const auto white = [](char x) { return x == ' ' || x == '\n' || x == '\r' || x == '\t' || x == '\f'; };
    std::vector<std::pair<std::size_t, std::size_t>> parts;
    for (std::size_t at = 0; at < c.text.size();) {
        auto end = at + 1;
        while (end < c.text.size() && white(c.text[end]) == white(c.text[at])) ++end;
        parts.emplace_back(at, end);
        at = end;
    }
    if (c.kind != CommandKind::Text || c.text_axis != TextAxis::Horizontal || !c.shaped_text ||
        parts.size() < 2 || white(c.text.front()) || c.shaped_text->runs.empty() ||
        c.shaped_text->runs.front().glyphs.empty()) return {c};
    // A repeated table header has no source range, but its glyphs keep theirs.
    const auto from = c.text_node ? c.source_begin : c.shaped_text->runs.front().glyphs.front().source_begin;
    const auto until = c.text_node ? c.source_end : from + static_cast<std::uint32_t>(c.text.size());
    // The mark of a hyphenated line end replaces its source.
    if (c.text.size() != until - from && !c.text.ends_with("\u2010")) return {c};
    std::vector<Command> out;
    for (const auto& [at, end] : parts) {
        auto word = c;
        word.text = c.text.substr(at, end - at);
        const auto begin = from + static_cast<std::uint32_t>(at);
        const bool last = end == c.text.size();
        const auto stop = last ? until : from + static_cast<std::uint32_t>(end);
        if (c.text_node) word.source_begin = begin, word.source_end = stop;
        auto shape = std::make_shared<ShapedText>(*c.shaped_text);
        shape->runs.clear();
        float left = 0, right = 0;
        bool any = false;
        for (const auto& run : c.shaped_text->runs) {
            auto part = run;
            part.glyphs.clear();
            for (auto glyph : run.glyphs) {
                if (glyph.source_begin < begin || (!last && glyph.source_begin >= stop)) continue;
                if (!any) left = glyph.x;
                any = true;
                right = glyph.x + glyph.x_advance;
                glyph.x -= left;
                part.glyphs.push_back(glyph);
            }
            if (part.glyphs.empty()) continue;
            part.source_begin = part.glyphs.front().source_begin;
            part.source_end = part.glyphs.back().source_end;
            shape->runs.push_back(std::move(part));
        }
        if (!any) return {c};
        shape->x_advance = right - left;
        word.shaped_text = std::move(shape);
        word.box.x = word.text_x = c.box.x + left;
        word.box.width = (last ? c.box.width : right) - left;
        out.push_back(std::move(word));
    }
    return out;
}

inline Scene by_words(Scene scene) {
    std::vector<Command> commands;
    std::vector<std::uint32_t> at;
    for (const auto& c : scene.commands) {
        at.push_back(static_cast<std::uint32_t>(commands.size()));
        for (auto& word : words_of(c)) commands.push_back(std::move(word));
    }
    at.push_back(static_cast<std::uint32_t>(commands.size()));
    scene.commands = std::move(commands);
    for (auto& part : scene.column_fragments) {
        part.command_begin = at.at(part.command_begin);
        part.command_end = at.at(part.command_end);
    }
    for (auto& formula : scene.math) for (auto& node : formula.nodes) {
        node.command_begin = at.at(node.command_begin);
        node.command_end = at.at(node.command_end);
    }
    return scene;
}

} // namespace bookcore::html::test
