"""Verify a packed SDK against a release tag and locally staged release tree."""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import struct
import tarfile


def require(value, reason):
    if not value:
        raise SystemExit(reason)


def inspect_archive(data, abi):
    # Single-architecture BSD/GNU ar archives. Skip symbol and long-name tables.
    require(data.startswith(b'!<arch>\n'), f'{abi}: invalid library')
    offset, count = 8, 0
    while offset < len(data):
        header = data[offset:offset + 60]
        require(header[58:] == b'`\n', f'{abi}: invalid ar header')
        size = int(header[48:58])
        offset += 60
        require(0 <= size <= len(data) - offset, f'{abi}: invalid ar size')
        obj = memoryview(data)[offset:offset + size]
        offset += size + size % 2
        name = header[:16].strip()
        if name.startswith(b'#1/'):
            length = int(name[3:])
            name, obj = bytes(obj[:length]).rstrip(b'\0'), obj[length:]
        if name in (b'/', b'//', b'/SYM64/') or name.startswith(b'__.SYMDEF'):
            continue
        count += 1
        if abi.startswith(('android-', 'harmony-')):
            machine = 183 if abi.endswith('arm64-v8a') else 62
            require(obj[:6] == b'\x7fELF\x02\x01' and struct.unpack_from('<HH', obj, 16) == (1, machine),
                    f'{abi}: unexpected ELF object {name}')
        else:
            require(obj[:4] == b'\xcf\xfa\xed\xfe' and struct.unpack_from('<I', obj, 4)[0] == 0x100000c,
                    f'{abi}: expected arm64 Mach-O {name}')
            platform = {'macos': 1, 'ios-device': 2, 'maccatalyst': 6, 'ios-simulator': 7}[abi]
            pos, found = 32, False
            for _ in range(struct.unpack_from('<I', obj, 16)[0]):
                cmd, length = struct.unpack_from('<II', obj, pos)
                require(8 <= length <= len(obj) - pos, f'{abi}: invalid load command')
                if cmd == 0x32:  # LC_BUILD_VERSION
                    found = struct.unpack_from('<I', obj, pos + 8)[0] == platform
                pos += length
            require(found, f'{abi}: wrong Apple platform {name}')
    require(count and offset == len(data), f'{abi}: incomplete library')


def verify(package, directory, stage):
    version, revision = stage['release_identity']()
    manifest = json.loads((directory / 'build.json').read_bytes())
    meta = json.loads((directory / 'package.json').read_bytes())
    require(version == manifest['version'] == meta['version'], 'version mismatch')
    require(revision == manifest['revision'] == meta['readerCoreRevision'], 'revision mismatch')
    require(stage['payload_digest'](directory) == manifest['payloadSha256'], 'payload mismatch')
    suffix = '' if manifest['features']['mobi'] else '-no-mobi'
    platform = next((p for p in stage['platform_slices']
                     if meta['name'].endswith('/reader-core-' + p + suffix)), None)
    require(platform and set(manifest['sha256']) == set(stage['platform_slices'][platform]), 'unexpected slices')
    expected = {'package/' + f.relative_to(directory).as_posix(): f
                for f in directory.rglob('*') if f.is_file()}
    libs = set()
    for abi, hashes in manifest['sha256'].items():
        require(set(hashes) == set(stage['archives']) | (set() if suffix else {'bookcore_mobi'}),
                f'{abi}: unexpected libraries')
        for name, digest in hashes.items():
            path = directory / 'lib' / abi / f'lib{name}.a'
            libs.add(path)
            data = path.read_bytes()
            require(hashlib.sha256(data).hexdigest() == digest, f'{path}: hash mismatch')
            inspect_archive(data, abi)
    require(libs == set((directory / 'lib').rglob('*.a')), 'extra library')
    with tarfile.open(package, 'r:gz') as archive:
        for member in archive:
            if member.isdir():
                continue
            require(member.isfile() and member.name in expected, f'unexpected entry {member.name}')
            require(archive.extractfile(member).read() == expected.pop(member.name).read_bytes(),
                    f'packaged bytes differ for {member.name}')
    require(not expected, f'missing files {list(expected)}')
    print(hashlib.sha256(package.read_bytes()).hexdigest(), package.name, sep='  ')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('package', type=Path)
    parser.add_argument('staged_directory', type=Path)
    args = parser.parse_args()
    verify(args.package, args.staged_directory, runpy.run_path(str(Path(__file__).with_name('stage-native.py'))))
