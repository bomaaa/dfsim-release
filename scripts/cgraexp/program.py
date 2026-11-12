"""Host programs for dfsim's program mode (dfsim --program, src/program.h).

A `Program` is a list of DMA transfers and kernel launches with
dependencies, written by a runtime script; `ProgramRunner` runs it against
a memory system (the `region`/`cache` lines of a --system file), with
initial memory images and dumps, and caches the result under the hash of
everything it depends on, like `Runner` does for single runs.

    p = Program()
    p.dma_engine('e0', chunk=64, lines=32)
    a = p.dma('a0', 'e0', ('dram', 0x0), ('spm', 0x0), bytes=32, rows=128, src_pitch=256)
    p.run('r0', graph, io_lines, orig=dfg, setup=200, after=[a])
    result = ProgramRunner(dfsim, work).run(system_lines, p, init={'dram': {...}}, dump=['dram'])
"""
import hashlib
import json
import os
import subprocess
import time
from dataclasses import dataclass, field
from pathlib import Path

from .runner import _digest, _key


@dataclass
class Program:
    engines: list = field(default_factory=list)
    commands: list = field(default_factory=list)  # (kind, id, fields, files)

    def dma_engine(self, name, chunk=64, lines=16, rate=1):
        self.engines.append(f'dma_engine {name} chunk={chunk} lines={lines} rate={rate}')
        return name

    def dma(self, cid, engine, src, dst, bytes, rows=1, src_pitch=None, dst_pitch=None, after=()):
        """src, dst: (region, byte address). Returns cid for after= lists."""
        f = {'engine': engine, 'src': f'{src[0]}:0x{src[1]:x}', 'dst': f'{dst[0]}:0x{dst[1]:x}',
             'bytes': bytes, 'rows': rows, 'src_pitch': src_pitch or bytes, 'dst_pitch': dst_pitch or bytes}
        self.commands.append(('dma', cid, f, self._after(after), {}))
        return cid

    def run(self, cid, graph, io_lines, orig=None, setup=0, after=()):
        """io_lines: the launch's mem= lines (regions and caches come from the system).
        graph/orig: paths, or (name, text) pairs for files the runner should write."""
        files = {'io': ('io', '\n'.join(io_lines) + '\n')}
        for key, value in (('graph', graph), ('orig', orig)):
            if value is not None:
                files[key] = value
        self.commands.append(('run', cid, {'setup': setup}, self._after(after), files))
        return cid

    @staticmethod
    def _after(after):
        return [a for a in after if a]


@dataclass
class ProgramResult:
    cycles: int
    completed: bool
    timeline: list   # dicts: id, kind, ready, start, end, bytes
    stats: str       # --stats output (memory regions, caches)
    dumps: dict      # region -> {byte address: word}
    run_dir: str
    wall_s: float


class ProgramRunner:
    """Runs Programs with one dfsim binary, caching each under `work`/programs/."""

    def __init__(self, dfsim, work):
        self.dfsim = Path(dfsim).resolve()
        self.work = Path(work).resolve()

    def run(self, system_lines, program, init=None, dump=(), max_cycles=200_000_000):
        """init: {region: {byte address: 32-bit word}}; dump: regions to read back."""
        init = init or {}
        texts = self._render(program)
        system = '\n'.join(system_lines) + '\n'
        init_text = {r: ''.join(f'{a:08X}:{w & 0xFFFFFFFF:08X}\n' for a, w in sorted(words.items()))
                     for r, words in init.items()}
        external = sorted({p for _, _, path in texts['files'] if path is not None for p in [path]})
        spec = {'dfsim': _digest(self.dfsim), 'system': system, 'program': texts['program'],
                'written': {name: hashlib.sha256(t.encode()).hexdigest() for name, t, _ in texts['files'] if t},
                'external': {str(p): _digest(p) for p in external},
                'init': {r: hashlib.sha256(t.encode()).hexdigest() for r, t in init_text.items()},
                'dump': sorted(dump), 'max_cycles': max_cycles}
        key = _key(spec)
        run_dir = self.work / 'programs' / key[:2] / key
        done = run_dir / 'result.json'
        if done.exists():
            return ProgramResult(**json.loads(done.read_text()))
        run_dir.mkdir(parents=True, exist_ok=True)
        for name, text, _ in texts['files']:
            if text is not None:
                (run_dir / name).write_text(text)
        (run_dir / 'program.txt').write_text(texts['program'])
        (run_dir / 'system.txt').write_text(system)
        cmd = [str(self.dfsim), '--program', 'program.txt', '--system', 'system.txt', '--stats',
               '--program-out', 'timeline.csv', '--max-cycles', str(max_cycles)]
        for r, t in init_text.items():
            (run_dir / f'init_{r}.txt').write_text(t)
            cmd += ['--mem-init', f'{r}=init_{r}.txt']
        for r in dump:
            cmd += ['--mem-dump', f'{r}=dump_{r}.txt']
        t0 = time.time()
        p = subprocess.run(cmd, cwd=run_dir, capture_output=True, text=True)
        wall = time.time() - t0
        (run_dir / 'dfsim.log').write_text(p.stdout + p.stderr)
        if p.returncode not in (0, 2):
            raise RuntimeError(f'dfsim --program failed ({p.returncode}), see {run_dir}/dfsim.log:\n{p.stderr[-2000:]}')
        timeline = []
        lines = (run_dir / 'timeline.csv').read_text().splitlines()
        header = lines[0].split(',')
        for l in lines[1:]:
            row = dict(zip(header, l.split(',')))
            timeline.append({k: (v if k in ('id', 'kind') else int(v)) for k, v in row.items()})
        dumps = {}
        for r in dump:
            words = {}
            for l in (run_dir / f'dump_{r}.txt').read_text().splitlines():
                l = l.split('#')[0].strip()
                if l:
                    a, d = l.split(':')
                    words[int(a, 16)] = int(d, 16)
            dumps[r] = words
        cycles = int(p.stdout.rsplit('cycles=', 1)[1].split()[0])
        result = ProgramResult(cycles=cycles, completed=p.returncode == 0, timeline=timeline,
                               stats='\n'.join(l for l in p.stdout.splitlines() if l.startswith('Memory')),
                               dumps={r: {str(a): w for a, w in d.items()} for r, d in dumps.items()},
                               run_dir=str(run_dir), wall_s=round(wall, 2))
        tmp = run_dir / 'result.json.partial'
        tmp.write_text(json.dumps(vars(result)))
        os.replace(tmp, done)
        return result

    @staticmethod
    def _render(program):
        """program.txt plus (file name, text or None, external path or None) for its files."""
        lines, files, names = list(program.engines), [], {}
        for kind, cid, f, after, fs in program.commands:
            fields = dict(f)
            for key, value in fs.items():
                if isinstance(value, tuple):  # (name hint, text): written into the run dir
                    hint, text = value
                    digest = hashlib.sha256(text.encode()).hexdigest()[:12]
                    name = names.get(digest)
                    if name is None:
                        name = names[digest] = f'{hint}-{digest}.{"txt" if key == "io" else "dot"}'
                        files.append((name, text, None))
                    fields[key] = name
                else:
                    path = Path(value).resolve()
                    files.append((str(path), None, path))
                    fields[key] = str(path)
            if after:
                fields['after'] = ','.join(after)
            lines.append(f'{kind} {cid} ' + ' '.join(f'{k}={v}' for k, v in fields.items()))
        return {'program': '\n'.join(lines) + '\n', 'files': files}
