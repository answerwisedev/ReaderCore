#if defined(NDEBUG)
#error "Flow interaction tests require assertions"
#endif
#include "book/core/html_interaction.h"
#include "book/core/html_scene_cache.h"

#include <cassert>
#include <stdexcept>

using namespace bookcore::html;

namespace {
Scene sample() {
    Scene scene;
    scene.width = 100;
    scene.height = 100;
    scene.fragmentation_breaks = {{0}, {100}};
    scene.text_nodes.push_back({1, "海AB辺"});
    FontDefinition font;
    font.id = 1;
    font.families = {"Test"};
    font.size = 20;
    scene.fonts.push_back(font);
    auto add = [&](std::uint32_t start, std::uint32_t end, Box box, TextAxis axis) {
        auto& c = scene.commands.emplace_back();
        c.kind = CommandKind::Text;
        c.text = scene.text_nodes.front().text.substr(start, end - start);
        c.text_node = 1;
        c.source_begin = start;
        c.source_end = end;
        c.font = 1;
        c.text_axis = axis;
        c.box = box;
        return &c;
    };
    add(0, 3, {60, 10, 20, 20}, TextAxis::VerticalUpright);
    auto shape = std::make_shared<ShapedText>();
    shape->font_size = 20;
    auto& run = shape->runs.emplace_back();
    run.font.source = "sample";
    run.source_begin = 3;
    run.source_end = 5;
    run.glyphs = {{10, 3, 4, 0, 0, 8, 0}, {11, 4, 5, 8, 0, 12, 0}};
    shape->x_advance = 20;
    add(3, 5, {60, 30, 20, 20}, TextAxis::VerticalSideways)->shaped_text = shape;
    add(5, 8, {30, 10, 20, 20}, TextAxis::VerticalUpright);
    return scene;
}

void check(const Scene& scene) {
    const SceneTextIndex index(scene);
    const auto hit = [&](float x, float y, unsigned offset, Box expected) {
        const auto direct = hit_test_text(scene, x, y, 0);
        const auto indexed = index.hit_test(x, y, 0);
        assert(direct && indexed && direct->anchor == indexed->anchor);
        assert((direct->anchor == TextAnchor{1, offset}));
        assert(direct->caret == expected && indexed->caret == expected);
    };
    hit(75, 12, 0, {60, 10, 20, 0});
    hit(61, 27, 3, {60, 30, 20, 0});
    hit(75, 32, 3, {60, 30, 20, 0});
    hit(61, 36, 4, {60, 38, 20, 0});
    hit(61, 49, 5, {60, 50, 20, 0});
    hit(45, 12, 5, {30, 10, 20, 0});
    assert(!index.hit_test(52, 25, 0));
    assert((index.caret_geometry({1, 5}, true)->bounds == Box{60, 50, 20, 0}));
    assert((index.caret_geometry({1, 5})->bounds == Box{30, 10, 20, 0}));
    assert(index.caret_geometry({1, 4})->vertical);
    const auto selection = index.selection_geometry({1, 8}, {1, 0});
    const auto boxes = selection_boxes(scene, {1, 0}, {1, 8});
    assert(selection.size() == 2 && boxes.size() == 2);
    assert((boxes[0] == Box{30, 10, 20, 20} && boxes[1] == Box{60, 10, 20, 40}));
    for (std::size_t i = 0; i < boxes.size(); ++i)
        assert(selection[i].vertical && selection[i].bounds == boxes[i]);
    assert(index.selected_text({1, 0}, {1, 8}) == "海AB辺");
    assert((index.selection_geometry({1, 0}, {1, 8}, 39, 49).at(0).bounds == Box{60, 38, 20, 12}));
}
}

int main() {
    auto scene = sample();
    check(scene);
    check(deserialize_scene(serialize_scene(scene)));
    for (int i = 0; i < 2; ++i) {
        auto& c = scene.commands.front();
        if (!i) c.kind = CommandKind::Fill;
        else { c.kind = CommandKind::Text; c.text_axis = static_cast<TextAxis>(255); }
        bool rejected = false;
        try { (void)serialize_scene(scene); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected);
    }
}
