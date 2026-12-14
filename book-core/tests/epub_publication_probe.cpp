#include "book/core/epub_publication.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace {

class DirectoryResources final : public bookcore::ResourceProvider {
public:
    explicit DirectoryResources(std::filesystem::path root)
        : root_(std::filesystem::canonical(std::move(root))) {}

    std::optional<bookcore::ResourceInfo> describe(
        std::string_view href) const override {
        try {
            const auto path = resolve(href);
            if (!std::filesystem::is_regular_file(path)) return std::nullopt;
            return bookcore::ResourceInfo{
                {std::string(href), "application/octet-stream"},
                bookcore::ResourceType::Text,
                std::filesystem::file_size(path),
                true,
            };
        } catch (...) {
            return std::nullopt;
        }
    }

    bool read(std::string_view href,
              const bookcore::ResourceReadCallback& callback) override {
        try {
            std::ifstream input(resolve(href), std::ios::binary);
            if (!input) return false;
            std::array<std::uint8_t, 64 * 1024> buffer{};
            while (input) {
                input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
                const auto count = input.gcount();
                if (count > 0 && !callback(bookcore::ResourceChunk(
                        buffer.data(), static_cast<std::size_t>(count)))) return false;
            }
            return input.eof();
        } catch (...) {
            return false;
        }
    }

private:
    std::filesystem::path resolve(std::string_view href) const {
        const auto candidate = std::filesystem::canonical(root_ / std::string(href));
        auto root = root_.begin();
        auto value = candidate.begin();
        while (root != root_.end() && value != candidate.end() && *root == *value) {
            ++root;
            ++value;
        }
        if (root != root_.end()) throw std::runtime_error("resource escaped root");
        return candidate;
    }

    std::filesystem::path root_;
};

std::size_t navigation_count(const std::vector<bookcore::epub::NavigationNode>& nodes) {
    std::size_t result = nodes.size();
    for (const auto& node : nodes) result += navigation_count(node.children);
    return result;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: book_core_epub_publication_probe <extracted-root>...\n";
        return 2;
    }
    int failures = 0;
    for (int index = 1; index < argc; ++index) {
        try {
            DirectoryResources resources(argv[index]);
            bookcore::epub::PublicationOpenOptions fast_options;
            fast_options.read_navigation = false;
            const auto fast = bookcore::epub::open_publication(
                resources, "META-INF/container.xml", {}, fast_options);
            const auto complete = bookcore::epub::open_publication(resources);
            if (fast.package_href != complete.package_href ||
                fast.manifest.size() != complete.manifest.size() ||
                fast.spine.size() != complete.spine.size()) {
                throw std::runtime_error("fast and complete package views disagree");
            }
            std::cout << "OK\t" << argv[index] << "\t" << complete.metadata.title
                      << "\tmanifest=" << complete.manifest.size()
                      << "\tspine=" << complete.spine.size()
                      << "\ttoc=" << navigation_count(complete.table_of_contents)
                      << "\n";
        } catch (const std::exception& error) {
            ++failures;
            std::cout << "ERROR\t" << argv[index] << "\t" << error.what() << "\n";
        }
    }
    return failures == 0 ? 0 : 1;
}
