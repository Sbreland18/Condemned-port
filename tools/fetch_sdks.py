#!/usr/bin/env python3
"""Fetch the pinned third-party SDK files the port builds against (headers) and ships next to
the executable (signed DLLs), into git-ignored folders under runtime/thirdparty/.

Each SDK is pinned to one release (a commit of its official GitHub repository); every file is
downloaded from that commit and checked against the SHA-256 recorded here, so a changed or
corrupted download is refused. Versions, URLs and licences: docs/third-party-licenses.md.

    py tools/fetch_sdks.py            # fetch what is missing or wrong
    py tools/fetch_sdks.py --check    # only report the state, download nothing

The build works without them: CMake compiles an SDK's integration only when its files are
present (see runtime/CMakeLists.txt), and the game then offers only the upscalers it has.
"""

import argparse
import hashlib
import os
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

SDKS = [
    {
        # AMD FSR SDK (FidelityFX SDK) v2.4.0: FSR upscaling through the FFX API loader. The
        # listed files are MIT-licensed (Kits/FidelityFX/docs/license.md, second section).
        'name': 'AMD FSR SDK v2.4.0',
        'base': 'https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/'
                '7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/',
        'dest': 'runtime/thirdparty/fidelityfx',
        'files': [
            ('api/include/ffx_api.h', '4d9dcf243ef5efbf03340a02f16b51a22053243a22e8a9a0b3ce91c26982b4bf'),
            ('api/include/ffx_api.hpp', 'af441486342abfeb189c5672f3216a28446b582ad314ec4e754b81e20bb8a840'),
            ('api/include/ffx_api_types.h', '53f07c113a9ba493f297656e4481b6539aed0afc9f3cc8da682aa477d270c46c'),
            ('api/include/ffx_api_loader.h', '18d1901dbbc881e8131b91c65ad44bb3b4a1de6c31435d5b75236f16727ba80e'),
            ('api/include/dx12/ffx_api_dx12.h', 'c9afbc3c4c673723e9e5369a666f0ff54560543b5a93537f8ff453bf1c3bf530'),
            ('api/include/dx12/ffx_api_dx12.hpp', 'a4f02dcf86ed5c05f76b3cb83d8b3410f0b8c96f5d6042e48cca30dd25bac7f2'),
            ('upscalers/include/ffx_upscale.h', '13091e7fe5fd9c82b1fb7c044b9f08f664d9653f599d2ea500738709236fca4d'),
            ('upscalers/include/ffx_upscale.hpp', '52066379fd629080ed5c9a2821627cd7a3b972e6592565c7f3fa54a95404bac0'),
            ('signedbin/amd_fidelityfx_loader_dx12.dll', 'e2191d3c0828be45eb8affd4e3ec0378f2293adc345b772a7170edcf3b021ecb'),
            ('signedbin/amd_fidelityfx_upscaler_dx12.dll', 'aad4fccccb29084a655f9a4f9f613bd22c8c03fb4a0f8840148cc6543b4ccace'),
            ('docs/license.md', '32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb'),
        ],
    },
    {
        # Intel XeSS SDK v3.0.2: XeSS Super Resolution (D3D12). Intel Simplified Software
        # License (binary redistribution, LICENSE.txt).
        'name': 'Intel XeSS SDK v3.0.2',
        'base': 'https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/',
        'dest': 'runtime/thirdparty/xess',
        'files': [
            ('inc/xess/xess.h', '98dc435f5aed252d83a161fc1f86223f20c67eb863214fe3b5cb215a3f6e3319'),
            ('inc/xess/xess_d3d12.h', 'a582a60c3e39ee6fd6aa4871e23082cfb5ec510f98a19fc04acf7a7edb2f6b6c'),
            ('inc/xess/xess_debug.h', '067d2ba4cc8380d83b36d4648412cd1f911f7990085b0a063ae5b4adb0cce358'),
            ('inc/xess/xess_d3d12_debug.h', 'a1c1c2a2f10fa3602fbefbbb89d567c3ce92eaacc13448587b8d9eff1f151f53'),
            ('bin/libxess.dll', '251659dd84a3e84de67c886a4186e01f3eca49b00641906fe38bb6b807e5d5b7'),
            ('LICENSE.txt', '784be42c39a4a4d03cf85d88e15e59d75828fca773ce45b8dbfffbd7eaf208df'),
            ('third-party-programs.txt', 'e8d8899dbfc4de0e8ca25560be9358e03c1405d7c956d20a1838c3c709b9b51c'),
        ],
    },
]


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--check', action='store_true', help='report only, download nothing')
    args = ap.parse_args()
    bad = 0
    for sdk in SDKS:
        print(sdk['name'])
        for rel, digest in sdk['files']:
            path = os.path.join(ROOT, sdk['dest'], *rel.split('/'))
            if os.path.isfile(path) and sha256(path) == digest:
                print('  ok       ' + rel)
                continue
            if args.check:
                print('  missing  ' + rel)
                bad += 1
                continue
            os.makedirs(os.path.dirname(path), exist_ok=True)
            tmp = path + '.part'
            with urllib.request.urlopen(sdk['base'] + rel) as r, open(tmp, 'wb') as f:
                while chunk := r.read(1 << 20):
                    f.write(chunk)
            if sha256(tmp) != digest:
                os.remove(tmp)
                print('  REFUSED  ' + rel + ' (SHA-256 does not match the pinned release)')
                bad += 1
                continue
            os.replace(tmp, path)
            print('  fetched  ' + rel)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
