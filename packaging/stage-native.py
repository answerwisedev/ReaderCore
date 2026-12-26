"""Stage compiled ReaderCore static archives and headers into a versioned npm package."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess


root = Path(__file__).resolve().parents[1]
platform_slices = {
    'android': ('android-arm64-v8a', 'android-x86_64'),
    'apple': ('ios-device', 'ios-simulator', 'macos', 'maccatalyst'),
    'harmony': ('harmony-arm64-v8a', 'harmony-x86_64'),
}
archives = (
    'book_core', 'bookcore_brotli', 'bookcore_harfbuzz', 'bookcore_woff2',
    'bookcore_zlib', 'bookcore_unibreak', 'dictionary_core',
    'dictionary_lzokay', 'freetype', 'gumbo', 'litehtml', 'lunasvg', 'plutovg',
    'reader_domain', 'SheenBidi',
)


def release_identity():
    version = (root / 'VERSION').read_text().strip()
    tag = 'refs/tags/v' + version
    revision = subprocess.check_output(
        ['git', 'rev-parse', '--verify', tag + '^{commit}'], cwd=root, text=True).strip()
    inputs = ('VERSION', 'CMakeLists.txt', 'book-core', 'dictionary-core', 'reader-domain',
              'LICENSE', 'THIRD_PARTY_NOTICES.md', 'packaging')
    if subprocess.run(['git', 'diff', '--quiet', revision, '--', *inputs], cwd=root).returncode:
        raise SystemExit('Native build inputs differ from the ReaderCore release tag')
    untracked = subprocess.check_output(
        ['git', 'ls-files', '--others', '--exclude-standard', '--', *inputs], cwd=root, text=True,
    )
    if untracked:
        raise SystemExit('Remove untracked native inputs before staging the release')
    return version, revision


def slice_archives(directory, mobi):
    # Some release builders collect only the archives, without the CMake cache.
    # Check the actual adapter object in every slice, including such flat builds.
    cache = directory / 'CMakeCache.txt'
    if cache.exists():
        flags = [line.split('=', 1)[1].upper() for line in cache.read_text().splitlines()
                 if line.startswith('BOOKCORE_ENABLE_MOBI:BOOL=')]
        allowed = ('ON', 'YES', 'TRUE', '1') if mobi else ('OFF', 'NO', 'FALSE', '0')
        if len(flags) != 1 or flags[0] not in allowed:
            raise SystemExit(f'Unexpected BOOKCORE_ENABLE_MOBI in {cache}')
    result = {}
    for name in (*archives, 'bookcore_mobi'):
        matches = list(directory.rglob(f'lib{name}.a'))
        if name == 'bookcore_mobi' and not mobi:
            if matches:
                raise SystemExit(f'Unexpected MOBI archive in {directory}. Use a fresh OFF build')
            continue
        if len(matches) != 1:
            raise SystemExit(f'Expected one archive for {directory}/{name}, got {matches}')
        result[name] = matches[0]
    # Android and Harmony archives use GNU long names, which Apple's ar -t
    # prints as offsets. Both GNU and BSD archives store the member name.
    core = result['book_core'].read_bytes()
    markers = (b'mobi_publication.cpp.o', b'extract_publication_directory', b'mobi_init')
    if not core.startswith(b'!<arch>\n') or any((marker in core) != mobi for marker in markers):
        raise SystemExit(f'Unexpected MOBI adapter in {result["book_core"]}')
    if any(marker not in core for marker in (b'rc_font_bundle_add_face', b'rc_abi_version',
                                              b'rc_scene_validate', b'replay_page')):
        raise SystemExit(f'Incomplete ReaderCore C interface in {result["book_core"]}')
    return result


def payload_digest(destination):
    # Keep the byte order and LF terminators in sync with ReaderCoreBinary.cmake.
    paths = ['LICENSE', 'THIRD_PARTY_NOTICES.md']
    for folder in ('include', 'licenses'):
        paths.extend(p.relative_to(destination).as_posix()
                     for p in (destination / folder).rglob('*') if p.is_file())
    digest = hashlib.sha256()
    for name in sorted(paths):
        value = hashlib.sha256((destination / name).read_bytes()).hexdigest()
        digest.update(f'{value}  {name}\n'.encode('utf-8'))
    return digest.hexdigest()


def stage(args, version, revision):
    mobi = not args.without_mobi
    destination = args.destination
    if destination.exists() and any(destination.iterdir()):
        raise SystemExit('Stage into an empty directory to avoid mixing native packages')
    # Validate every slice before copying any of them.
    slices = {abi: slice_archives(args.builds / abi, mobi) for abi in getattr(args, 'slices', None) or platform_slices[args.platform]}
    hashes = {}
    for abi, modules in slices.items():
        libraries = destination / 'lib' / abi
        libraries.mkdir(parents=True)
        hashes[abi] = {}
        for name, source in modules.items():
            output = libraries / source.name
            shutil.copyfile(source, output)
            if args.strip:
                subprocess.run([str(args.strip), '--strip-debug', str(output)], check=True)
            hashes[abi][name] = hashlib.sha256(output.read_bytes()).hexdigest()

    headers = destination / 'include'
    ignore = None if mobi else shutil.ignore_patterns('mobi_publication.h')
    for module in ('book-core', 'dictionary-core', 'reader-domain'):
        shutil.copytree(root / module / 'include', headers, dirs_exist_ok=True, ignore=ignore)
    third_party = root / 'book-core/third_party'
    shutil.copytree(third_party / 'freetype/include', headers, dirs_exist_ok=True)
    shutil.copytree(third_party / 'litehtml/src/gumbo/include', headers, dirs_exist_ok=True)
    for header in (third_party / 'libunibreak/src').glob('*.h'):
        shutil.copyfile(header, headers / header.name)
    for file in ('LICENSE', 'THIRD_PARTY_NOTICES.md'):
        shutil.copyfile(root / file, destination / file)
    licenses = destination / 'licenses'
    for component in (third_party, root / 'dictionary-core/third_party',
                      root / 'book-core/data/unicode', root / 'book-core/data/hyphenation'):
        for notice in component.glob('**/*'):
            if not mobi and 'libmobi' in notice.relative_to(component).parts:
                continue
            if notice.is_file() and notice.name.lower().startswith(('license', 'copying', 'ftl.txt')):
                output = licenses / notice.relative_to(root)
                output.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(notice, output)
    # libunibreak carries notices in source comments rather than a LICENSE file.
    notices = []
    for path in sorted((third_party / 'libunibreak/src').glob('*.[ch]')):
        content = path.read_text()
        if 'Copyright (C)' in content:
            start = content.index('Copyright (C)')
            end = content.index('*/', start)
            notices.append(path.name + '\n' + content[content.rindex('/*', 0, start):end + 2])
    target = licenses / 'book-core/third_party/libunibreak/NOTICES.txt'
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text('\n\n'.join(notices) + '\n')
    shutil.copyfile(Path(__file__).with_name('ReaderCoreBinary.cmake'), destination / 'ReaderCoreBinary.cmake')
    (destination / 'build.json').write_text(json.dumps({
        'version': version, 'revision': revision, 'features': {'mobi': mobi}, 'sha256': hashes,
        'payloadSha256': payload_digest(destination),
        # Set only by build-local.py. Clients refuse such a package unless asked for it.
        **({'local': True} if getattr(args, 'local', False) else {}),
    }, indent=2) + '\n')
    suffix = '' if mobi else '-no-mobi'
    (destination / 'package.json').write_text(json.dumps({
        'name': f'{args.scope}/reader-core-{args.platform}{suffix}',
        'version': version,
        'readerCoreRevision': revision,
        'description': 'Compiled ReaderCore static libraries and C++ interface headers',
        'files': ['lib', 'include', 'licenses', 'LICENSE', 'THIRD_PARTY_NOTICES.md',
                  'ReaderCoreBinary.cmake', 'build.json'],
    }, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('platform', choices=platform_slices)
    parser.add_argument('builds', type=Path, help='Directory containing one CMake build directory per slice')
    parser.add_argument('destination', type=Path)
    parser.add_argument('--strip', type=Path, help='LLVM strip for pruning debug sections from ELF archives')
    parser.add_argument('--scope', default='@answerkit', help='npm package scope (default: @answerkit)')
    parser.add_argument('--without-mobi', action='store_true',
                        help='Require BOOKCORE_ENABLE_MOBI=OFF in every slice and stage a -no-mobi package')
    stage(parser.parse_args(), *release_identity())
