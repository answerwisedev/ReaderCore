"""Build an unreleased ReaderCore package from this checkout for one client platform.

python3 packaging/build-local.py android        # writes build-local/android/package
READER_CORE_BINARY_ROOT=.../build-local/android/package   # then build the client

The package is marked `local` and names the exact sources it was built from.
It is for emulators and simulators on this machine, never for a release.
"""
import argparse
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('stage_native', Path(__file__).with_name('stage-native.py'))
native = importlib.util.module_from_spec(spec)
spec.loader.exec_module(native)


def toolchain(name):
    if name.startswith('android-'):
        ndk = Path(os.environ.get('ANDROID_NDK_HOME') or max(
            (Path.home() / 'Library/Android/sdk/ndk').iterdir(), key=lambda p: tuple(map(int, p.name.split('.')))))
        return [f'-DCMAKE_TOOLCHAIN_FILE={ndk}/build/cmake/android.toolchain.cmake',
                '-DANDROID_ABI=' + name.removeprefix('android-'), '-DANDROID_PLATFORM=android-29',
                '-DANDROID_STL=c++_static']
    if name.startswith('harmony-'):
        sdk = Path(os.environ.get('DEVECO_HOME', '/Applications/DevEco-Studio.app/Contents')) / 'sdk/default'
        return [f'-DCMAKE_TOOLCHAIN_FILE={sdk}/openharmony/native/build/cmake/ohos.toolchain.cmake',
                '-DOHOS_ARCH=' + name.removeprefix('harmony-')]
    if name == 'maccatalyst':
        sdk_path = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
        flags = f'-target arm64-apple-ios17.0-macabi -isysroot {sdk_path} -isystem {sdk_path}/System/iOSSupport/usr/include'
        return ['-DCMAKE_SYSTEM_NAME=Darwin', f'-DCMAKE_OSX_SYSROOT={sdk_path}',
                '-DCMAKE_OSX_ARCHITECTURES=arm64',
                f'-DCMAKE_C_FLAGS={flags}', f'-DCMAKE_CXX_FLAGS={flags}']
    if name.startswith('ios-'):
        sdk = 'iphonesimulator' if name == 'ios-simulator' else 'iphoneos'
        return ['-DCMAKE_SYSTEM_NAME=iOS', f'-DCMAKE_OSX_SYSROOT={sdk}',
                '-DCMAKE_OSX_DEPLOYMENT_TARGET=17.0', '-DCMAKE_OSX_ARCHITECTURES=arm64']
    return ['-DCMAKE_OSX_ARCHITECTURES=arm64']


def source_identity():
    inputs = ('VERSION', 'CMakeLists.txt', 'book-core', 'dictionary-core', 'reader-domain', 'packaging')
    names = subprocess.check_output(['git', 'ls-files', '-z', '--cached', '--others', '--exclude-standard',
                                     '--', *inputs], cwd=root).split(b'\0')
    digest = hashlib.sha256()
    for name in sorted({n.decode() for n in names if n}):
        path = root / name
        if path.is_file():
            digest.update(f'{hashlib.sha256(path.read_bytes()).hexdigest()}  {name}\n'.encode())
    return (root / 'VERSION').read_text().strip() + '-local', 'local-' + digest.hexdigest()[:40]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('platform', choices=native.platform_slices)
    parser.add_argument('--slice', action='append', help='only this slice, repeatable')
    parser.add_argument('--cmake', default=os.environ.get('CMAKE') or shutil.which('cmake') or 'cmake')
    args = parser.parse_args()
    wanted = tuple(args.slice or native.platform_slices[args.platform])
    if not set(wanted) <= set(native.platform_slices[args.platform]):
        parser.error(f'Slices are {", ".join(native.platform_slices[args.platform])}')
    base = root / 'build-local' / args.platform
    version, revision = source_identity()
    for name in wanted:
        subprocess.run([args.cmake, '-S', root, '-B', base / name, '-DCMAKE_BUILD_TYPE=Release',
                        '-DREADER_CORE_BUILD_TESTS=OFF', '-DREADER_CORE_BUILD_EXAMPLES=OFF',
                        '-DCMAKE_POSITION_INDEPENDENT_CODE=ON', *toolchain(name)], check=True)
        subprocess.run([args.cmake, '--build', base / name, '--parallel', str(os.cpu_count())], check=True)
    if source_identity() != (version, revision):
        raise SystemExit('Sources changed during the build. Run it again')
    package = base / 'package'
    if package.exists():
        shutil.rmtree(package)
    options = argparse.Namespace(platform=args.platform, builds=base, destination=package, strip=None,
                                 scope='@answerkit', without_mobi=False, slices=wanted, local=True)
    native.stage(options, version, revision)
    print(f'{package}\n{version} {revision}')


if __name__ == '__main__':
    main()
