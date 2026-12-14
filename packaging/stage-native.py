"""Stage compiled ReaderCore static archives and headers into a versioned npm package."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess


root = Path(__file__).resolve().parents[1]
platform_slices = {
    'android': ('android-arm64-v8a', 'android-x86_64'),
    'apple': ('ios-device', 'ios-simulator', 'macos'),
    'harmony': ('harmony-arm64-v8a', 'harmony-x86_64'),
}
archives = (
    'book_core', 'bookcore_brotli', 'bookcore_harfbuzz', 'bookcore_mobi',
    'bookcore_woff2', 'bookcore_zlib', 'bookcore_unibreak', 'dictionary_core',
    'dictionary_lzokay', 'freetype', 'gumbo', 'litehtml', 'lunasvg', 'plutovg',
    'reader_domain', 'SheenBidi',
)
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('platform', choices=platform_slices)
parser.add_argument('builds', type=Path, help='Directory containing one CMake build directory per slice')
parser.add_argument('destination', type=Path)
parser.add_argument('--strip', type=Path, help='LLVM strip for pruning debug sections from ELF archives')
parser.add_argument('--scope', default='@answerkit', help='npm package scope (default: @answerkit)')
args = parser.parse_args()
version = (root / 'VERSION').read_text().strip()
tag = 'v' + version
tag_commit = subprocess.check_output(['git', 'rev-list', '-n', '1', tag], cwd=root, text=True).strip()
inputs = ('VERSION', 'CMakeLists.txt', 'book-core', 'dictionary-core', 'reader-domain')
if subprocess.run(['git', 'diff', '--quiet', tag, '--', *inputs], cwd=root).returncode:
    raise SystemExit('Native build inputs differ from the ReaderCore release tag')
untracked = subprocess.check_output(
    ['git', 'ls-files', '--others', '--exclude-standard', '--', *inputs], cwd=root, text=True,
)
if untracked:
    raise SystemExit('Remove untracked native inputs before staging the release')
destination = args.destination
destination.mkdir(parents=True, exist_ok=True)
for abi in platform_slices[args.platform]:
    libraries = destination / 'lib' / abi
    libraries.mkdir(parents=True, exist_ok=True)
    for name in archives:
        matches = list((args.builds / abi).rglob(f'lib{name}.a'))
        if len(matches) != 1:
            raise SystemExit(f'Expected one archive for {abi}/{name}, got {matches}')
        output = libraries / matches[0].name
        shutil.copyfile(matches[0], output)
        if args.strip:
            subprocess.run([str(args.strip), '--strip-debug', str(output)], check=True)

headers = destination / 'include'
for module in ('book-core', 'dictionary-core', 'reader-domain'):
    shutil.copytree(root / module / 'include', headers, dirs_exist_ok=True)
third_party = root / 'book-core/third_party'
shutil.copytree(third_party / 'freetype/include', headers, dirs_exist_ok=True)
shutil.copytree(third_party / 'litehtml/src/gumbo/include', headers, dirs_exist_ok=True)
for header in (third_party / 'libunibreak/src').glob('*.h'):
    shutil.copyfile(header, headers / header.name)
shutil.copyfile(root / 'LICENSE', destination / 'LICENSE')
licenses = destination / 'licenses'
for component in (third_party, root / 'dictionary-core/third_party'):
    for notice in component.glob('**/*'):
        if notice.is_file() and notice.name.lower().startswith(('license', 'copying')):
            output = licenses / notice.relative_to(root)
            output.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(notice, output)
shutil.copyfile(Path(__file__).with_name('ReaderCoreBinary.cmake'), destination / 'ReaderCoreBinary.cmake')
(destination / 'build.json').write_text(json.dumps({'version': version, 'revision': tag_commit}) + '\n')
(destination / 'package.json').write_text(json.dumps({
    'name': f'{args.scope}/reader-core-{args.platform}',
    'version': version,
    'description': 'Compiled ReaderCore static libraries and C++ interface headers',
    'files': ['lib', 'include', 'licenses', 'LICENSE', 'ReaderCoreBinary.cmake', 'build.json'],
}, indent=2) + '\n')
