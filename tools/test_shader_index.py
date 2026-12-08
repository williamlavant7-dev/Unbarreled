"""The game files' shader index (runtime/nvn/shader_prep.c: Unity's Shader and ComputeShader objects) on synthetic
serialized files (tools/test_shader_index.c): no game files. Exits non-zero when a check fails."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
with tempfile.TemporaryDirectory() as directory:
    d = Path(directory)
    (d / 'shader_variants.inc').write_text('""\n')  # (the shipped list: not needed here)
    exe = d / ('shader-index-test.exe' if os.name == 'nt' else 'shader-index-test')
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) +
                   ['-std=gnu11', '-O1', '-Iruntime', '-Iruntime/nvn', f'-I{d}', 'tools/test_shader_index.c',
                    '-lpthread', '-o', str(exe)], cwd=ROOT, check=True)
    r = subprocess.run([str(exe), str(d / 'files')], capture_output=True, text=True)
    print(r.stdout, end='')
    sys.exit(r.returncode)
