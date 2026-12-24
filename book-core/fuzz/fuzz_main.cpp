// Self-contained driver for toolchains without libFuzzer (Apple clang).
//
//   reader-layout-fuzz SEED_DIR... [--runs N] [--seconds S] [--timeout S] [--out DIR] [--seed N] [--fork]
//   reader-layout-fuzz --replay FILE...
//
// Mutates the seed inputs with HTML/CSS-aware operations. Before each run the
// input is written to OUT/current.bin; a crash, sanitizer abort or watchdog
// timeout leaves it there for reproduction. Exit 0 means no finding.
// With --fork every input runs in a child process; findings are saved as
// OUT/finding-N.bin and the campaign continues. Exit 1 then means findings.
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

const char* const kTokens[] = {
    "<p>", "</p>", "<div>", "</div>", "<span>", "</span>", "<a id=\"m\"/>", "<a href=\"#m\">",
    "</a>", "<br/>", "<img src=\"x.png\"/>", "<table><tr><td>", "</td></tr></table>",
    "<td>", "<th>", "<ul><li>", "</li></ul>", "<ruby>漢<rt>かん</rt></ruby>",
    "<math><mfrac><mi>a</mi><mn>2</mn></mfrac></math>", "<svg width=\"10\" height=\"10\"/>",
    "<figure><figcaption>", "</figcaption></figure>", "<aside epub:type=\"footnote\" id=\"n\">",
    "<pre>", "</pre>", "<h1>", "</h1>", "<!--", "-->", "<![CDATA[", "]]>", "&amp;", "&#x10FFFF;",
    " style=\"", "\"", "<style>", "</style>",
    "writing-mode:vertical-rl;", "writing-mode:vertical-lr;", "column-count:3;", "column-width:5em;",
    "column-span:all;", "float:left;", "float:right;", "clear:both;", "display:none;",
    "display:inline-block;", "display:flex;", "display:grid;", "display:table;", "display:table-cell;",
    "display:list-item;", "position:absolute;", "position:relative;", "position:fixed;",
    "top:-9999px;", "margin:-50px;", "padding:30%;", "width:0;", "height:0;", "width:200%;",
    "max-width:1px;", "line-height:0;", "font-size:0;", "font-size:400px;", "text-indent:-9999px;",
    "letter-spacing:-5px;", "white-space:pre;", "white-space:nowrap;", "overflow:hidden;",
    "break-before:page;", "break-after:page;", "break-inside:avoid;", "page-break-before:always;",
    "orphans:99;", "widows:99;", "text-combine-upright:all;", "direction:rtl;", "unicode-bidi:bidi-override;",
    "transform:rotate(90deg);", "visibility:hidden;", "border:40px solid red;", "box-sizing:border-box;",
    "::first-letter{float:left;font-size:5em}", "p::before{content:'x'}", "@page{margin:0}",
    "\xe4\xb8\xad\xe6\x96\x87", "\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a", "\xf0\x9f\x98\x80", "\xe2\x80\x8b",
};

Bytes read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return Bytes{std::istreambuf_iterator<char>(file), {}};
}

void write(const fs::path& path, const Bytes& data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

std::string current_path;

void on_timeout(int) {
    static const char message[] = "TIMEOUT: input did not finish, see current.bin\n";
    (void)!::write(2, message, sizeof message - 1);
    std::_Exit(3);
}

Bytes mutate(const std::vector<Bytes>& seeds, std::mt19937_64& rng) {
    auto pick = [&](std::size_t n) { return static_cast<std::size_t>(rng() % n); };
    Bytes out = seeds[pick(seeds.size())];
    if (out.empty()) out.push_back(0);
    const int steps = 1 + static_cast<int>(pick(8));
    for (int i = 0; i < steps; ++i) {
        const std::size_t at = out.size() > 1 ? 1 + pick(out.size() - 1) : out.size();
        switch (pick(7)) {
        case 0: case 1: {  // insert a markup or style token
            const char* token = kTokens[pick(std::size(kTokens))];
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), token, token + std::strlen(token));
            break;
        }
        case 2:  // flip a byte
            if (at < out.size()) out[at] ^= static_cast<std::uint8_t>(1u << pick(8));
            break;
        case 3: {  // delete a range
            if (at < out.size()) {
                const std::size_t n = std::min(out.size() - at, 1 + pick(32));
                out.erase(out.begin() + static_cast<std::ptrdiff_t>(at),
                          out.begin() + static_cast<std::ptrdiff_t>(at + n));
            }
            break;
        }
        case 4: {  // duplicate a range, which nests and repeats structures
            if (at < out.size()) {
                const std::size_t n = std::min(out.size() - at, 1 + pick(256));
                Bytes copy(out.begin() + static_cast<std::ptrdiff_t>(at),
                           out.begin() + static_cast<std::ptrdiff_t>(at + n));
                const int times = 1 + static_cast<int>(pick(4));
                for (int t = 0; t < times; ++t) out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), copy.begin(), copy.end());
            }
            break;
        }
        case 5: {  // splice in part of another seed
            const Bytes& other = seeds[pick(seeds.size())];
            if (other.size() > 1) {
                const std::size_t from = 1 + pick(other.size() - 1);
                const std::size_t n = std::min(other.size() - from, 1 + pick(512));
                out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), other.begin() + static_cast<std::ptrdiff_t>(from),
                           other.begin() + static_cast<std::ptrdiff_t>(from + n));
            }
            break;
        }
        default:  // change viewport and entry point
            out[0] = static_cast<std::uint8_t>(rng());
        }
        if (out.size() > 60 * 1024) out.resize(60 * 1024);
    }
    return out;
}

int usage() {
    std::fprintf(stderr, "usage: reader-layout-fuzz SEED_DIR... [--runs N] [--seconds S] [--timeout S]"
                         " [--out DIR] [--seed N] | --replay FILE...\n");
    return 2;
}
} // namespace

int main(int argc, char** argv) {
    std::vector<fs::path> inputs;
    long runs = 10000, seconds = 0, timeout = 10;
    std::uint64_t seed = 1;
    fs::path out = "fuzz-out";
    bool replay = false, fork_mode = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (arg == "--replay") replay = true;
        else if (arg == "--fork") fork_mode = true;
        else if (arg == "--runs" || arg == "--seconds" || arg == "--timeout" || arg == "--seed" || arg == "--out") {
            const char* v = value();
            if (!v) return usage();
            if (arg == "--runs") runs = std::atol(v);
            else if (arg == "--seconds") seconds = std::atol(v);
            else if (arg == "--timeout") timeout = std::atol(v);
            else if (arg == "--seed") seed = std::strtoull(v, nullptr, 10);
            else out = v;
        } else inputs.emplace_back(arg);
    }
    if (inputs.empty()) return usage();
    std::signal(SIGALRM, on_timeout);
    if (replay) {
        for (const auto& path : inputs) {
            const auto data = read(path);
            alarm(static_cast<unsigned>(timeout));
            LLVMFuzzerTestOneInput(data.data(), data.size());
            alarm(0);
            std::printf("ok %s\n", path.string().c_str());
        }
        return 0;
    }
    std::vector<Bytes> seeds;
    for (const auto& dir : inputs) {
        for (const auto& entry : fs::recursive_directory_iterator(dir)) {
            if (!entry.is_regular_file()) continue;
            const auto ext = entry.path().extension();
            if (ext != ".html" && ext != ".xhtml" && ext != ".htm" && ext != ".bin") continue;
            Bytes data = read(entry.path());
            if (ext != ".bin") data.insert(data.begin(), static_cast<std::uint8_t>(seeds.size()));
            if (data.size() <= 60 * 1024) seeds.push_back(std::move(data));
        }
    }
    if (seeds.empty()) {
        std::fprintf(stderr, "no seed inputs found\n");
        return 2;
    }
    fs::create_directories(out);
    current_path = (out / "current.bin").string();
    std::mt19937_64 rng(seed);
    const auto start = std::chrono::steady_clock::now();
    long done = 0, findings = 0;
    for (; done < runs; ++done) {
        if (seconds && std::chrono::steady_clock::now() - start > std::chrono::seconds(seconds)) break;
        // Replay every seed unmodified first, then mutate.
        const Bytes data = done < static_cast<long>(seeds.size()) ? seeds[static_cast<std::size_t>(done)] : mutate(seeds, rng);
        write(current_path, data);
        if (!fork_mode) {
            alarm(static_cast<unsigned>(timeout));
            LLVMFuzzerTestOneInput(data.data(), data.size());
            alarm(0);
            continue;
        }
        const pid_t child = fork();
        if (child < 0) { std::perror("fork"); return 2; }
        if (child == 0) {
            alarm(static_cast<unsigned>(timeout));
            LLVMFuzzerTestOneInput(data.data(), data.size());
            std::_Exit(0);
        }
        int status = 0;
        waitpid(child, &status, 0);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) continue;
        const char* kind = WIFSIGNALED(status) ? "signal" : WEXITSTATUS(status) == 3 ? "timeout" : "abort";
        const auto saved = out / ("finding-" + std::to_string(++findings) + "-" + kind + ".bin");
        write(saved, data);
        std::fprintf(stderr, "finding %ld (%s) after %ld inputs: %s\n", findings, kind, done, saved.string().c_str());
    }
    fs::remove(current_path);
    std::printf("%ld inputs from %zu seeds, seed %llu, %ld findings\n", done, seeds.size(),
                static_cast<unsigned long long>(seed), findings);
    return findings ? 1 : 0;
}
