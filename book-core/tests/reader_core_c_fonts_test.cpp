// Inspect the public scene cache, without reaching into opaque C handles.
#include "book/core/reader_core_c.h"
#include "book/core/html_scene_cache.h"

#include <cassert>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef NDEBUG
#error This test requires assertions
#endif

static std::vector<uint8_t> read_font(const char* path) {
    std::ifstream stream(path, std::ios::binary);
    assert(stream);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv) {
    assert(argc == 3 && (rc_features() & RC_FEATURE_FONT_STYLES));
    auto* bundle = rc_font_bundle_create();
    assert(bundle);
    char error[256] = {};
    {
        const auto japanese = read_font(argv[1]);
        const auto latin = read_font(argv[2]);
        assert(rc_font_bundle_add_memory(bundle, japanese.data(), japanese.size(), "JP",
                                         error, sizeof(error)) == RC_OK);
        // Deliberately reuse one file with distinct declared styles. The
        // descriptor must follow host metadata, not the file or load order.
        const auto add = [&](const char* key, uint16_t weight, int italic) {
            return rc_font_bundle_add_face(bundle, latin.data(), latin.size(), key, "Body Serif",
                                           weight, italic, error, sizeof(error));
        };
        assert(add("bad", 0, 0) == RC_ERR_INVALID_ARG && *error);
        assert(add("bad", 1001, 0) == RC_ERR_INVALID_ARG && *error);
        assert(add("bad", 400, 2) == RC_ERR_INVALID_ARG && *error);
        assert(add(nullptr, 400, 0) == RC_ERR_INVALID_ARG && *error);
        assert(add("heavy", 700, 0) == RC_OK && !*error);
        assert(add("heavy", 400, 0) == RC_ERR_INVALID_ARG && *error);
        assert(rc_font_bundle_add_face(bundle, latin.data(), SIZE_MAX, "oversize", "Body Serif",
                                       400, 0, error, sizeof(error)) == RC_ERR_LIMIT);
        assert(add("slant", 400, 1) == RC_OK);
        assert(add("normal", 400, 0) == RC_OK);
    }
    const char* doc =
        "<style>body,p{margin:0;font-family:Missing,'bODY sERIF',JP;font-size:20px}"
        ".b{font-weight:700}.i{font-style:italic}</style>"
        "<p>Regular</p><p class='b'>Bold</p><p class='i'>Italic</p><p>風</p>";
    for (const auto engine : {RC_ENGINE_FLOW, RC_ENGINE_RICH}) {
        auto options = rc_layout_options_default(400, 500);
        options.engine = engine;
        rc_layout_session_t* session = nullptr;
        assert(rc_layout_create(doc, std::strlen(doc), nullptr, bundle, &options,
                                &session, error, sizeof(error)) == RC_OK);
        assert(rc_layout_resolved_engine(session) == engine);
        uint8_t* data = nullptr;
        size_t size = 0;
        assert(rc_layout_serialize_scene(session, &data, &size, error, sizeof(error)) == RC_OK);
        rc_layout_destroy(session);
        const auto scene = bookcore::html::deserialize_scene({data, size});
        rc_free(data);
        std::string text;
        for (const auto& cmd : scene.commands) {
            if (cmd.kind != bookcore::html::CommandKind::Text || cmd.text.empty()) continue;
            assert(cmd.shaped_text && !cmd.shaped_text->runs.empty());
            const auto& face = cmd.shaped_text->runs.front().font;
            const auto key = cmd.text == "Bold" ? "heavy" : cmd.text == "Italic" ? "slant" :
                             cmd.text == "風" ? "JP" : "normal";
            assert(face.source == key);
            assert(face.weight == (cmd.text == "Bold" ? 700 : 400));
            assert(face.italic == (cmd.text == "Italic"));
            for (const auto& run : cmd.shaped_text->runs)
                for (const auto& glyph : run.glyphs) assert(glyph.id);
            text += cmd.text;
        }
        assert(text == "RegularBoldItalic風");
    }
    rc_font_bundle_destroy(bundle);
}
