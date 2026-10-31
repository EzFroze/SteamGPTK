#!/usr/bin/env python3
"""Build only the Unix Steam bridge. PE bridges stay pinned, including HL2's fix.

No configured Wine tree, MinGW, CrossOver, or Apple GPTK is required: this Unix
library uses Wine's checked-in headers and links to the free runner's ntdll.so.
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

REPO = Path(__file__).resolve().parent.parent
CACHE = Path.home() / 'Library/Caches/steamgptk-free/downloads'
WINE = '2df1ee28039cf84776eb1421ed90bd154cebb65f'

def run(*args, **kwargs):
    return subprocess.check_output(args, text=True, **kwargs).strip()

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def download(name, url, sha):
    path = CACHE / name
    if not path.is_file() or digest(path) != sha:
        part = path.with_suffix(path.suffix + '.part')
        subprocess.run(['curl', '-fsSL', '--retry', '2', '-o', str(part), url], check=True)
        if digest(part) != sha:
            raise RuntimeError('Checksum mismatch: ' + name)
        part.replace(path)
    return path

def main():
    CACHE.mkdir(parents=True, exist_ok=True)
    headers_archive = download('wine-headers-' + WINE + '.tar.gz',
        'https://codeload.github.com/wine-mirror/wine/tar.gz/' + WINE,
        '4e2914aa29827f17ccbdb78f3bf5670d8dba79016e3904ce8ef9a2b9debdd3b5')
    engine = download('WS12WineSikarugir11.0_1.tar.xz',
        'https://github.com/Sikarugir-App/Engines/releases/download/v1.0/WS12WineSikarugir11.0_1.tar.xz',
        '67e29fb3d74f363af39c69ba11f9b13a79812c5db07cf4748672658e4a200a0e')
    subprocess.run([str(REPO / 'lsteamclient/fetch.sh')], cwd=REPO, check=True)
    tree = REPO / 'build/lsteamclient'
    import re
    sources = re.findall(r'^\s*([A-Za-z0-9_]+\.cpp)\s*\\?\s*$',
                         (tree / 'Makefile.in').read_text(), re.M)
    if len(sources) < 200:
        raise RuntimeError('Incomplete Unix bridge source list')
    signature = hashlib.sha256()
    for value in [WINE, digest(engine), Path(__file__).read_text(), run('clang++', '--version'),
                  run('xcrun', '--sdk', 'macosx', '--show-sdk-path')]:
        signature.update(value.encode())
    # Include headers as well as sources: generated Valve headers are part of ABI.
    for path in sorted(tree.rglob('*')):
        if path.is_file():
            signature.update(str(path.relative_to(tree)).encode())
            signature.update(bytes.fromhex(digest(path)))
    build = REPO / 'build/free-bridge' / signature.hexdigest()[:20]
    result = build / 'lsteamclient.so'
    if not result.is_file():
        build.mkdir(parents=True, exist_ok=True)
        headers = build / 'wine'
        headers.mkdir(exist_ok=True)
        subprocess.run(['tar', 'xzf', str(headers_archive), '-C', str(headers), '--strip-components=1',
                        'wine-' + WINE + '/include'], check=True)
        subprocess.run(['tar', 'xf', str(engine), '-C', str(build),
                        'wswine.bundle/lib/wine/x86_64-unix/ntdll.so'], check=True)
        ntdll = build / 'wswine.bundle/lib/wine/x86_64-unix/ntdll.so'
        if run('lipo', '-archs', str(ntdll)) != 'x86_64':
            raise RuntimeError('Free ntdll has the wrong architecture')
        flags = ['-arch', 'x86_64', '-mmacosx-version-min=26.0', '-I' + str(tree), '-I' + str(headers / 'include'),
                 '-D__WINESRC__', '-DSTEAM_API_EXPORTS', '-Dprivate=public', '-Dprotected=public',
                 '-DWINE_UNIX_LIB', '-fPIC', '-fasynchronous-unwind-tables', '-O2']
        def compile_source(name):
            obj = build / (name[:-4] + '.o')
            if not obj.is_file():
                proc = subprocess.run(['clang++', *flags, '-c', str(tree / name), '-o', str(obj)],
                                      text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                if proc.returncode:
                    obj.unlink(missing_ok=True)
                    raise RuntimeError(name + '\n' + proc.stdout)
            return obj
        print('==> Building free x86_64 Unix Steam bridge (' + str(len(sources)) + ' sources)', flush=True)
        with ThreadPoolExecutor(max_workers=4) as pool:
            objects = list(pool.map(compile_source, sources))
        part = result.with_suffix('.part.so')
        subprocess.run(['clang++', '-arch', 'x86_64', '-mmacosx-version-min=26.0', '-dynamiclib', '-o', str(part),
                        '-install_name', '@rpath/lsteamclient.so', '-Wl,-rpath,@loader_path/',
                        *map(str, objects), str(ntdll), '-Wl,-undefined,dynamic_lookup'], check=True)
        if part.stat().st_size < 1000000 or run('lipo', '-archs', str(part)) != 'x86_64':
            raise RuntimeError('Incomplete free Unix bridge')
        if b'np_overlay_shim_set_active' not in part.read_bytes():
            raise RuntimeError('Overlay input callback is missing from the bridge')
        signed = subprocess.run(['codesign', '-dv', str(part)], capture_output=True, text=True)
        if 'not signed at all' not in signed.stderr:
            raise RuntimeError('Wine x86_64 Unix bridge must be unsigned')
        part.replace(result)
    # Exercise the actual dispatch table from the shipping binary, rather than
    # just searching its strings. The old seed bridge fails this regression.
    headers = build / 'wine'
    ntdll = build / 'wswine.bundle/lib/wine/x86_64-unix/ntdll.so'
    check = build / 'overlay-callback-check'
    subprocess.run(['clang++', '-arch', 'x86_64', '-I' + str(tree),
                    '-I' + str(headers / 'include'), '-D__WINESRC__', '-DWINE_UNIX_LIB',
                    '-Wno-macro-redefined', '-Wno-pragma-pack',
                    str(REPO / 'bridge/tests/overlay-callback.cpp'), '-o', str(check)], check=True)
    subprocess.run([str(check), str(result)],
                   env=dict(os.environ, DYLD_LIBRARY_PATH=str(ntdll.parent)), check=True)
    if not re.search(r'^\s*minos 26\.0$', run('vtool', '-show-build', str(result)), re.M):
        raise RuntimeError('Unix bridge must support macOS 26.0')
    destination = Path(sys.argv[1]) if len(sys.argv) > 1 else REPO / 'app/Sources/SteamGPTKApp/Resources/payload/bridge/x86_64-unix-lsteamclient.so'
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(result, destination)
    print('==> Free Unix bridge staged: ' + str(destination), flush=True)

if __name__ == '__main__':
    main()
