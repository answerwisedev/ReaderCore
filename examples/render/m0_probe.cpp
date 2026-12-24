// Test-only observation of the same chapter entry point used by the clients.
// Never emit book text, resource paths or author-supplied warning strings.
#include "resources.h"
#include "text_platform.h"
#include "book/core/reader.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    const bool count_only = argc == 3 && std::string(argv[2]) == "--count";
    if (!count_only && argc != 6) return 2;
    try {
        const auto index = count_only ? 1 : std::stoul(argv[2]);
        if (!index) return 2;
        reader_render::Resources resources(argv[1], index - 1);
        const auto* book = resources.publication();
        if (count_only) {
            std::cout << (book ? book->spine.size() : 1) << '\n';
            return 0;
        }
        // Several fonts may be given, separated by ':' (CJK books need a CJK face).
        std::vector<std::filesystem::path> fonts;
        for (std::string list = argv[5]; !list.empty();) {
            const auto end = list.find(':');
            fonts.emplace_back(list.substr(0, end));
            list = end == std::string::npos ? std::string{} : list.substr(end + 1);
        }
        reader_render::TextPlatform host(resources, fonts);
        bookcore::reader::Options options;
        options.language = resources.language();
        if (book && reader_render::uses_fixed_page(book->spine.at(index - 1)))
            options.fixed_media = resources.spine_resource(index - 1).media_type;
        options.fonts = [&](auto id, const auto&) { return host.font_cascade(id); };
        const auto path = resources.source_path();
        const auto page = bookcore::reader::layout(resources.read(path), path, std::stof(argv[3]),
                                                   std::stof(argv[4]), host, options);
        const auto& d = page.diagnostics;
        const auto plain = std::ranges::count(d.items, bookcore::html::DiagnosticCode::Unsupported,
                                              &bookcore::html::LayoutDiagnostic::code);
        std::cout << std::boolalpha
                  << "{\"fixed\":" << d.fixed << ",\"columns\":" << d.requested.columns
                  << ",\"plain\":" << plain
                  << ",\"verticalRL\":" << d.requested.vertical_rl
                  << ",\"verticalLR\":" << d.requested.vertical_lr
                  << ",\"math\":" << d.requested.math
                  << ",\"needsFonts\":" << d.needs_fonts
                  << ",\"warnings\":" << page.scene.warnings.size()
                  << ",\"commands\":" << page.scene.commands.size()
                  << ",\"links\":" << page.scene.links.size()
                  << ",\"anchors\":" << page.scene.anchors.size() << "}\n";
        return 0;
    } catch (const std::exception&) {
        std::cerr << "Unable to open or lay out chapter\n";
        return 1;
    }
}
