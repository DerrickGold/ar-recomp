"""Build the Builder's offline room renderer. No ROM or editor exports as input."""
import base64
import gzip
import json
import os
from pathlib import Path
import re
import tempfile

from build_compositor import ROOT, build, shader_variants


def room_sections(path):
    keep = False
    lines = []
    for line in path.read_text().splitlines():
        if line.startswith('['):
            keep = line == '[effects]' or re.match(r'^\[(layers|emitter|field|source):01:01[:\]]', line)
        if keep:
            lines.append(line)
    return '\n'.join(lines) + '\n'


def main():
    source = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory() as tmp:
        target = Path(tmp) / 'renderer.html'
        build(target, os.environ.get('EMCC', 'emcc'))
        data = {
            'wasm': base64.b64encode(target.with_suffix('.wasm').read_bytes()).decode(),
            'shaders': shader_variants(),
            'scenery': room_sections(ROOT / 'diorama-layers.ini'),
            'effects': room_sections(ROOT / 'action-effects.ini'),
        }
    # Only the portable packet encoder and loader belong in a worker.
    packet = (source / 'shared_preview.js').read_text().split('if(window.__ACTION_PREVIEW_WASM__)', 1)[0]
    script = (source / 'webgl2_backend.js').read_text() + '\n' + packet
    script += '\nconst rendererData=' + json.dumps(data, separators=(',', ':')) + ';\n'
    out = ROOT / 'installer/internal/builder/assets/room-renderer.js.gz'
    out.write_bytes(gzip.compress(script.encode(), mtime=0))
    print(out, out.stat().st_size)


if __name__ == '__main__':
    main()
