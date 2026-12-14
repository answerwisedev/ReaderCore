#include "book/core/mobi_publication.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::vector<std::filesystem::path> publication_files(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    std::vector<fs::path> result;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file()) result.push_back(fs::relative(entry.path(), root));
    }
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<char> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

}  // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    using bookcore::mobi::ExtractionStatus;

    const auto unique = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path root = fs::temp_directory_path() / ("bookcore-mobi-" + unique);
    const fs::path missing = root / "missing.mobi";
    const fs::path output = root / "publication";

    const auto missing_result = bookcore::mobi::extract_publication_directory(
        missing.string(), output.string());
    assert(missing_result.status == ExtractionStatus::SourceNotFound);
    assert(!fs::exists(output));

    fs::create_directories(root);
    const fs::path source = root / "empty.mobi";
    std::ofstream(source, std::ios::binary).close();
    fs::create_directory(output);
    const auto existing_result = bookcore::mobi::extract_publication_directory(
        source.string(), output.string());
    assert(existing_result.status == ExtractionStatus::TargetAlreadyExists);
    fs::remove_all(output);
    const auto corrupt_result = bookcore::mobi::extract_publication_directory(
        source.string(), output.string());
    assert(corrupt_result.status != ExtractionStatus::Success);
    assert(!fs::exists(output));

    // A fixture is optional so the hermetic error-path checks remain runnable
    // in every build. CI/device corpus jobs pass real MOBI/KF8 samples here.
    for (int index = 1; index < argc; ++index) {
        const fs::path fixture = argv[index];
        const fs::path first = root / ("fixture-" + std::to_string(index) + "-a");
        const fs::path second = root / ("fixture-" + std::to_string(index) + "-b");
        const auto first_result = bookcore::mobi::extract_publication_directory(
            fixture.string(), first.string());
        const auto second_result = bookcore::mobi::extract_publication_directory(
            fixture.string(), second.string());
        assert(first_result.status == ExtractionStatus::Success);
        assert(second_result.status == ExtractionStatus::Success);
        assert(first_result.parts_written > 0);
        assert(first_result.bytes_written > 0);
        assert(fs::is_regular_file(first / "META-INF" / "container.xml"));
        assert(fs::is_regular_file(first / "OEBPS" / "content.opf"));

        const auto first_files = publication_files(first);
        const auto second_files = publication_files(second);
        assert(first_files == second_files);
        assert(std::any_of(first_files.begin(), first_files.end(), [](const fs::path& path) {
            return path.parent_path() == "OEBPS" &&
                   path.filename().string().starts_with("part");
        }));
        for (const auto& path : first_files) {
            assert(read_file(first / path) == read_file(second / path));
        }
    }

    fs::remove_all(root);
    return 0;
}
