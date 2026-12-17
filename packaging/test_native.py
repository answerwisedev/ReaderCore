"""Exercise both package layouts with local Release builds. Optional offline npm pack check."""
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tarfile
import tempfile
from types import SimpleNamespace


stage = runpy.run_path(str(Path(__file__).with_name('stage-native.py')))['stage']


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def package(root, name, builds, enabled, failure=None):
    slices = root / (name + '-slices')
    slices.mkdir()
    # Use real host archives under test-only slice labels. No ABI claims or
    # npm packages leave this temporary directory.
    for abi, source in zip(('android-arm64-v8a', 'android-x86_64'), builds):
        (slices / abi).symlink_to(source, target_is_directory=True)
    args = SimpleNamespace(builds=slices, destination=root / name, platform='android',
                           strip=None, scope='@fixture', without_mobi=not enabled)
    try:
        stage(args, '0.0.0', 'local-test')
    except SystemExit as error:
        if not failure or failure not in str(error):
            raise
        return
    require(not failure, f'{name} should have failed')
    package_name = json.loads((args.destination / 'package.json').read_text())['name']
    suffix = '' if enabled else '-no-mobi'
    require(package_name == '@fixture/reader-core-android' + suffix, 'package name')
    manifest = json.loads((args.destination / 'build.json').read_text())
    require(manifest['features']['mobi'] is enabled, 'MOBI manifest')
    for file in ('THIRD_PARTY_NOTICES.md', 'include/book/core/html_native_text.h', 'include/book/core/reader_core_c.h',
                 'include/book/core/html_flow.h', 'include/book/core/html_plate.h',
                 'include/book/core/html_math.h', 'include/book/core/math_metrics.h',
                 'include/book/core/epub_fixed.h', 'include/book/core/html_reading.h',
                 'include/book/core/epub_media_overlay.h', 'include/book/core/epub_overlay_index.h',
                 'licenses/book-core/data/unicode/LICENSE.txt'):
        require((args.destination / file).is_file(), file)
    for notice in ('freetype/docs/FTL.TXT', 'lunasvg/plutovg/source/FTL.TXT', 'libunibreak/NOTICES.txt'):
        require((args.destination / 'licenses/book-core/third_party' / notice).stat().st_size > 100, notice)
    for language in ('de-1996', 'en-us', 'es', 'fr', 'it', 'pt'):
        notice = Path('book-core/data/hyphenation') / language / 'LICENSE.txt'
        original = Path(__file__).resolve().parents[1] / notice
        require((args.destination / 'licenses' / notice).read_bytes() == original.read_bytes(),
                f'{language} hyphenation license')
    for file in ('include/book/core/mobi_publication.h', 'licenses/book-core/third_party/libmobi',
                 'licenses/book-core/third_party/libmobi/COPYING.GPL3',
                 'lib/android-arm64-v8a/libbookcore_mobi.a', 'lib/android-x86_64/libbookcore_mobi.a'):
        require((args.destination / file).exists() == enabled, file)
    return args.destination


def consumer(root, package_dir, name, requested=None, failure=None, revision=None):
    build = root / (name + '-consumer')
    args = ['cmake', '-S', str(root), '-B', str(build), '-DPACKAGE=' + str(package_dir)]
    if revision:
        args.append('-DREADER_CORE_REQUIRED_REVISION=' + revision)
    if requested:
        args.append('-DBOOKCORE_ENABLE_MOBI=' + requested)
    result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if failure:
        require(result.returncode and failure in result.stdout, result.stdout)
        return
    require(result.returncode == 0, result.stdout)
    subprocess.run(['cmake', '--build', str(build)], check=True)
    subprocess.run([build / 'consume'], check=True)
    fonts = Path(__file__).resolve().parents[1] / 'conformance'
    jp = fonts / 'experiments/fonts/FieldJP-Regular.otf'
    subprocess.run([build / 'c_consumer', jp], check=True)
    subprocess.run([build / 'sdk_consumer', jp, fonts / 'fonts/SourceSerif4-Regular.otf'], check=True)
    subprocess.run([build / 'font_consumer', jp, fonts / 'fonts/SourceSerif4-Regular.otf'], check=True)


def check_tarball(directory):
    name = subprocess.check_output(
        ['npm', 'pack', '--offline', '--ignore-scripts', '--silent', '--pack-destination', str(directory.parent)],
        cwd=directory, text=True).strip()
    expected = {'package/' + f.relative_to(directory).as_posix(): f
                for f in directory.rglob('*') if f.is_file()}
    with tarfile.open(directory.parent / name, 'r:gz') as archive:
        for member in archive:
            if member.isdir():
                continue
            require(member.isfile() and member.name in expected, member.name)
            source = expected.pop(member.name)
            require(archive.extractfile(member).read() == source.read_bytes(), member.name)
    require(not expected, f'missing from npm pack: {list(expected)}')


def check(root, on, off, pack):
    # Copy only consumer code. All headers and libraries must come from the staged package.
    tests = Path(__file__).resolve().parents[1] / 'book-core/tests'
    for name in ('reader_core_c_test.c', 'reader_core_c_fonts_test.cpp'):
        shutil.copyfile(tests / name, root / name)
    shutil.copyfile(tests.parents[1] / 'examples/sdk/main.cpp', root / 'sdk.cpp')
    (root / 'CMakeLists.txt').write_text('''cmake_minimum_required(VERSION 3.22.1)
project(consumer LANGUAGES C CXX)
# Select the package slice after compiler detection, using the host compiler.
set(ANDROID TRUE)
set(ANDROID_ABI arm64-v8a)
include("${PACKAGE}/ReaderCoreBinary.cmake")
if((BOOKCORE_ENABLE_MOBI AND NOT TARGET bookcore_mobi) OR
   (NOT BOOKCORE_ENABLE_MOBI AND TARGET bookcore_mobi))
    message(FATAL_ERROR "Unexpected MOBI target")
endif()
add_executable(sdk_consumer sdk.cpp)
target_compile_features(sdk_consumer PRIVATE cxx_std_20)
target_link_libraries(sdk_consumer PRIVATE book_core)
add_executable(consume main.cpp)
target_compile_features(consume PRIVATE cxx_std_20)
target_link_libraries(consume PRIVATE book_core)
add_executable(c_consumer reader_core_c_test.c)
set_target_properties(c_consumer PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON LINKER_LANGUAGE CXX)
target_link_libraries(c_consumer PRIVATE book_core)
add_executable(font_consumer reader_core_c_fonts_test.cpp)
target_compile_features(font_consumer PRIVATE cxx_std_20)
target_link_libraries(font_consumer PRIVATE book_core)
''')
    (root / 'main.cpp').write_text('''#include "book/core/plain_text.h"
#include "book/core/html_math.h"
#include "book/core/html_flow.h"
#include "book/core/html_native_text.h"
#include "book/core/math_metrics.h"
#include "book/core/epub_fixed.h"
#include "book/core/html_reading.h"
#include "book/core/epub_overlay_index.h"
#ifndef BOOKCORE_ENABLE_MOBI
#error "Missing feature flag"
#elif BOOKCORE_ENABLE_MOBI
#include "book/core/mobi_publication.h"
#elif __has_include("book/core/mobi_publication.h")
#error "Unexpected MOBI header"
#endif
int main() {
    using namespace bookcore::html;
    using namespace bookcore::epub;
    struct Host final : Platform {
        std::uint32_t id = 0;
        void font_face(const FontFace&) override {}
        Font font(const std::vector<std::string>&, float size, int, bool, int, float,
                  const std::vector<FontFeature>&) override {
            return {++id, size * .8f, size * .2f, size / 2, size / 2};
        }
        float measure(const std::string&, std::uint32_t) override { return 0; }
        std::string resolve(const std::string& s, const std::string&) override { return s; }
        std::string read_css(const std::string&) override { return {}; }
        Box image_size(const std::string&) override { return {}; }
    } host;
    FlowPageStream stream(FlowCursor(
        "<style>body{margin:0}div{height:48px}</style><div id='a'></div><div id='b'></div>",
        "sample.xhtml", 120, 64, host, {}));
    if (!stream.next() || stream.page().anchors.at(0).id != "a" || !stream.next() ||
        stream.page().anchors.at(0).id != "b" || !stream.done() || stream.next()) return 7;
    Scene scene;
    scene.text_nodes.push_back({1, "A book"});
    auto order = std::make_shared<ReadingOrder>();
    order->nodes = {{ReadingRole::Document}, {ReadingRole::Text, 1, 0, {}, "en", {}, {},
                    {{1, 0}, {1, 6}}}};
    scene.reading_order = order;
    const ReadingIndex reader(scene);
    MediaOverlay overlay;
    overlay.groups = {{"", {}, {}, {}, 0, 1}};
    overlay.cues = {{"", 0, {}, {"doc", ""}, MediaClip{"a.mp3", MediaTime{}, parse_media_clock("2s")}}};
    const OverlayTimeline playback(overlay);
    const OverlayTextIndex targets(overlay, "doc", scene);
    if (playback.duration() != MediaTime(2000000) || targets.node(0) != 1 ||
        targets.cues_at({1, 0}) != std::vector<std::size_t>{0}) return 6;
    const auto range = reader.speech_range(2, 2, 6, SpeechUnit::Utf16Units);
    if (reader.sequence().at(0).text != "A book" || !range || range->start.offset != 2) return 5;
    Publication book;
    book.spine.resize(2);
    book.spine.back().href = "OPS/two.xhtml";
    const NavigationIndex index(book);
    const auto dest = resolve_navigation_href("two.xhtml#p%202", "OPS/nav.xhtml");
    if (!dest || dest->fragment != "p 2" || index.spine_indices(*dest).size() != 1 ||
        index.spine_indices(*dest).front() != 1) return 4;
    for (auto& item : book.spine) item.rendition.layout = RenditionLayout::PrePaginated;
    const RenditionPlan plan(book, {960, 640});
    if (plan.view(0).pages.size() != 2 || plan.view(1).pages[0].side != PageSpread::Left) return 3;
    if (math_role_name(MathRole::Fraction) != "mfrac" ||
        math_operand_name(MathOperand::Denominator) != "denominator") return 2;
#if BOOKCORE_ENABLE_MOBI
    if (bookcore::mobi::extract_publication_directory("", "").ok()) return 1;
#endif
    return bookcore::plaintext::materialize("A short story").empty() ? 1 : 0;
}
''')
    for build, enabled in ((on, True), (off, False)):
        archive = build / 'book-core/libbook_core.a'
        compilation = build / 'compile_commands.json'
        if compilation.exists():
            commands = compilation.read_text()
            for source in ('third_party/libmobi/', 'src/mobi_publication.cpp'):
                require((source in commands) == enabled, f'{compilation} / {source}')
        symbols = subprocess.check_output(['nm', '-g', archive], text=True)
        for entry in ('mobi_init', 'extract_publication_directory'):
            require((entry in symbols) == enabled, f'{archive} / {entry}')
    full = package(root, 'full', [on, on], True)
    lean = package(root, 'lean', [off, off], False)
    if pack:
        check_tarball(full)
        check_tarball(lean)
    consumer(root, full, 'full', revision='local-test')
    consumer(root, full, 'pin', revision='wrong-revision', failure='does not match requested revision')
    for field in ('version', 'readerCoreRevision'):
        meta = full / 'package.json'
        original = meta.read_bytes()
        meta.write_text(json.dumps({**json.loads(original), field: 'stale'}))
        consumer(root, full, field, failure='package version or revision mismatch')
        meta.write_bytes(original)
    for path in ('include/book/core/reader_core_c.h', 'THIRD_PARTY_NOTICES.md',
                 'licenses/book-core/data/unicode/LICENSE.txt'):
        item = full / path
        original = item.read_bytes()
        item.write_bytes(original + b'\n')
        consumer(root, full, 'altered-' + item.name, failure='header or notice checksum mismatch')
        item.write_bytes(original)
    consumer(root, lean, 'lean')
    consumer(root, full, 'mismatch', 'OFF', 'does not match requested')
    consumer(root, lean, 'mismatch-off', 'ON', 'does not match requested')
    package(root, 'mixed', [on, off], True, 'Unexpected BOOKCORE_ENABLE_MOBI')
    package(root, 'wrong-mode', [on, on], False, 'Unexpected BOOKCORE_ENABLE_MOBI')

    # Also cover flat release slices that lack CMakeCache.txt.
    flat = root / 'flat'
    shutil.copytree(lean / 'lib/android-arm64-v8a', flat)
    full_libs = full / 'lib/android-arm64-v8a'
    (flat / 'libbookcore_mobi.a').symlink_to(full_libs / 'libbookcore_mobi.a')
    package(root, 'stale', [off, flat], False, 'Unexpected MOBI archive')
    (flat / 'libbookcore_mobi.a').unlink()
    shutil.copyfile(full_libs / 'libbook_core.a', flat / 'libbook_core.a')
    package(root, 'swapped', [flat, off], False, 'Unexpected MOBI adapter')
    shutil.copyfile(full_libs / 'libbook_core.a', lean / 'lib/android-arm64-v8a/libbook_core.a')
    consumer(root, lean, 'tampered', failure='archive checksum mismatch')


if __name__ == '__main__':
    if len(sys.argv) < 3 or sys.argv[3:] not in ([], ['--npm-pack']):
        sys.exit('usage: test_native.py ON_BUILD OFF_BUILD [--npm-pack]')
    with tempfile.TemporaryDirectory() as directory:
        check(Path(directory), Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), len(sys.argv) == 4)
    print('Passed MOBI feature, package, consumer and mixed-archive checks')
