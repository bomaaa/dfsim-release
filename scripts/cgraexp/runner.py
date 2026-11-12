"""Running, checking and caching runs."""
import concurrent.futures
import csv
import hashlib
import json
import math
import os
import re
import subprocess
import threading
import time
from dataclasses import dataclass, field
from functools import lru_cache
from itertools import product
from pathlib import Path
from typing import Optional

from .system import PER_STREAM, SHARED, CacheBudget, Coalescer, Grouping, Layout, Link, Memory
from .workload import Workload

_CYCLES_RE = re.compile(r'^Cycles to drain[^:]*:\s*(\d+)', re.M)
_REGION_RE = re.compile(r'^Memory region (\S+): (.*)$', re.M)
_DRAM_RE = re.compile(r'dram transactions: (\d+) read, (\d+) write')
_CACHE_RE = re.compile(r'^Memory cache (\S+) \(region \S+\): (.*)$', re.M)
_LINK_RE = re.compile(r'link \([^)]*\): (\d+) reads, (\d+) writes, (\d+) refused, avg ([\d.e+-]+) cycles queued')
_NAME_RE = re.compile(r'[^A-Za-z0-9_.]')


@dataclass(frozen=True)
class Run:
    """One dfsim simulation. Everything but `labels` is part of its identity."""
    workload: Workload
    memory: Memory
    grouping: Grouping = SHARED
    layout: Layout = PER_STREAM
    coalescer: object = None  # Coalescer, CacheBudget (needs caches) or None: one request per 4-byte access
    caches: Optional[Grouping] = None  # tiles -> cache within each region; None: the region's own coalescer
    link: Link = Link()                # cache -> backend link, with caches only
    tokens: int = 1000
    max_outstanding: int = 8
    clock_ns: float = 1.0
    max_cycles: int = 5_000_000
    seed: int = 1
    labels: tuple = field(default=(), compare=False)  # extra (column, value) pairs for the result row

    def __post_init__(self):
        # SRAM has no shared backend, so grouping, layout and coalescing cannot
        # change its timing: normalise them so all SRAM variants are one run.
        if self.memory.is_sram:
            object.__setattr__(self, 'grouping', SHARED)
            object.__setattr__(self, 'layout', PER_STREAM)
            object.__setattr__(self, 'coalescer', None)
            object.__setattr__(self, 'caches', None)
        if isinstance(self.coalescer, CacheBudget) and self.caches is None:
            raise ValueError('a CacheBudget is split over caches: set caches=')

    def params(self):
        c, k = self.coalescer, self.caches
        return {'kernel': self.workload.name, 'memory': self.memory.name, 'channels': self.memory.channels,
                'grouping': self.grouping.name, 'caches': k.name if k else '', 'layout': self.layout.name,
                'placement': 'per-region' if self.layout.per_region else 'global',
                'coalesce': ('budget' if isinstance(c, CacheBudget) else 'line') if c else 'none',
                'line_bytes': self.memory.line_bytes if c else '', 'prefetch': c.prefetch if c else '',
                'line_buffer': c.line_buffer if c else '', 'line_misses': c.line_misses if c else '',
                'write_lines': c.write_lines if c else '',
                'link_latency': self.link.latency if k else '', 'link_rate': self.link.rate if k else '',
                'link_queue': self.link.queue if k else '',
                'link_per_tiles': self.link.per_tiles or '' if k else '', 'tokens': self.tokens,
                'max_outstanding': self.max_outstanding, 'clock_ns': self.clock_ns}


@lru_cache(maxsize=None)
def _digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def _key(spec):
    return hashlib.sha256(json.dumps(spec, sort_keys=True).encode()).hexdigest()[:20]


class Runner:
    """Runs `Run`s with one dfsim binary, caching each under `work`/runs/."""

    def __init__(self, dfsim, work, jobs=None):
        self.dfsim = Path(dfsim).resolve()
        self.work = Path(work).resolve()
        self.jobs = jobs or max(1, (os.cpu_count() or 2) - 2)
        self._ref_locks = {}
        self._lock = threading.Lock()

    def spec(self, run):
        """The full identity of a run: its parameters plus the bytes of every input file.
        Keys added after the first version appear only when set, so older cached
        runs keep their keys."""
        m, c = run.memory, run.coalescer
        spec = {'dfsim': _digest(self.dfsim), 'mapped': _digest(run.workload.mapped),
                'orig': _digest(run.workload.orig), 'memory': m.name,
                'memory_config': None if m.is_sram else _digest(self.config_path(m)),
                'sram_latency': m.latency if m.is_sram else None, 'line_bytes': m.line_bytes if c else None,
                'coalescer': None if c is None else vars(c), 'grouping': run.grouping.name,
                'layout': run.layout.name, 'tokens': run.tokens, 'max_outstanding': run.max_outstanding,
                'clock_ns': run.clock_ns, 'max_cycles': run.max_cycles, 'seed': run.seed}
        if m.channels != 1:
            spec['channels'] = m.channels
        if isinstance(c, CacheBudget):  # fields added later appear only when set
            spec['coalescer'] = {'budget': {k: v for k, v in vars(c).items() if v is not None}}
        if run.layout.per_region:
            spec['layout_per_region'] = True
        if run.caches:
            spec['caches'] = run.caches.name
            spec['link'] = {k: v for k, v in vars(run.link).items() if v is not None}
        return spec

    def config_path(self, memory):
        """The memory's Ramulator2 config, derived for its channel count if needed."""
        if memory.channels == 1:
            return memory.config
        import yaml  # only needed to derive multi-channel configs
        base = yaml.safe_load(memory.config.read_text())
        text = yaml.safe_dump(memory.expand(base, memory.channels), sort_keys=False)
        path = self.work / 'configs' / f'{memory.config.stem}_ch{memory.channels}-{_key(text)[:12]}.yaml'
        if not path.exists():
            path.parent.mkdir(parents=True, exist_ok=True)
            tmp = path.with_suffix(f'.{threading.get_ident()}.partial')
            tmp.write_text(text)
            os.replace(tmp, path)
        return path

    def reference(self, workload, tokens, seed):
        """The raw DFG run that seeds the input streams and gives the expected outputs."""
        spec = {'dfsim': _digest(self.dfsim), 'orig': _digest(workload.orig), 'tokens': tokens, 'seed': seed}
        ref = self.work / 'ref' / f'{workload.name}-{_key(spec)}'
        with self._lock:
            lock = self._ref_locks.setdefault(ref, threading.Lock())
        with lock:
            if not (ref / 'done').exists():
                ref.mkdir(parents=True, exist_ok=True)
                with open(ref / 'dfsim.log', 'w') as log:
                    subprocess.run([str(self.dfsim), '--graph', str(workload.orig), '--random-inputs', str(tokens),
                                    '--seed', str(seed), '--quiet'], cwd=ref, stdout=log,
                                   stderr=subprocess.STDOUT, check=True)
                (ref / 'spec.json').write_text(json.dumps(spec, indent=1))
                (ref / 'done').write_text('')
        streams = {}
        for t in workload.tiles:
            streams[t.op] = [l.strip() for l in open(ref / f'{t.op}.hex') if l.strip()]
            if len(streams[t.op]) != tokens:
                raise ValueError(f'{ref}: stream {t.op} has {len(streams[t.op])} tokens, not {tokens}')
        return streams

    def run(self, run):
        spec = self.spec(run)
        key = _key(spec)
        run_dir = self.work / 'runs' / key[:2] / key
        done = run_dir / 'result.json'
        if done.exists():
            metrics = json.loads(done.read_text())['metrics']
        else:
            run_dir.mkdir(parents=True, exist_ok=True)
            metrics = self._simulate(run, run_dir)
            tmp = run_dir / 'result.json.partial'
            tmp.write_text(json.dumps({'spec': spec, 'params': run.params(), 'metrics': metrics}, indent=1))
            os.replace(tmp, done)
        return {**dict(run.labels), **run.params(), **metrics, 'run_dir': str(run_dir)}

    def sweep(self, runs, progress=True):
        """Runs every Run (cached ones are free) and returns their rows in order."""
        runs = list(runs)
        for w, tokens, seed in {(r.workload, r.tokens, r.seed) for r in runs}:
            self.reference(w, tokens, seed)
        rows, t0 = [None] * len(runs), time.time()
        with concurrent.futures.ThreadPoolExecutor(self.jobs) as pool:
            futures = {pool.submit(self.run, r): i for i, r in enumerate(runs)}
            for n, f in enumerate(concurrent.futures.as_completed(futures), 1):
                rows[futures[f]] = row = f.result()
                if progress and (n == len(runs) or row['correct'] != 'yes' or n % 100 == 0):
                    flag = '' if row['correct'] == 'yes' else f"  NOT BIT-EXACT: {row['run_dir']}"
                    print(f'[{n}/{len(runs)} {time.time() - t0:.0f}s]{flag}', flush=True)
        return rows

    def _simulate(self, run, run_dir):
        w, m = run.workload, run.memory
        tiles = w.tiles
        ref = self.reference(w, run.tokens, run.seed)
        region = {t.op: _NAME_RE.sub('_', run.grouping(t)) for t in tiles}
        regions = sorted(set(region.values()))
        if run.layout.per_region:
            place = {}
            for r in regions:
                place.update(run.layout([t for t in tiles if region[t.op] == r], run.tokens))
        else:
            place = run.layout(tiles, run.tokens)
        # A cache serves one region: a grouping that spans regions is split by them.
        cache = {t.op: _NAME_RE.sub('_', f'c_{region[t.op]}.{run.caches(t)}') for t in tiles} if run.caches else {}
        members = {}
        for t in tiles:
            if cache:
                members.setdefault(cache[t.op], []).append(t)

        lines = []
        for r in regions:
            if m.is_sram:
                lines.append(f'region {r} timing=fixed')
            else:
                args = f' {run.coalescer.region_args(m.line_bytes)}' if run.coalescer and not cache else ''
                lines.append(f'region {r} timing=ramulator config={self.config_path(m)} clock_ns={run.clock_ns}{args}')
        for name, group in sorted(members.items()):
            c = run.coalescer
            if isinstance(c, CacheBudget):
                c = c.share(len(group), len(tiles))
            args = f' {c.region_args(m.line_bytes)}' if c else ''
            lines.append(f'cache {name} region={region[group[0].op]}{args} {run.link.args(len(group))}')
        for t in tiles:
            extra = ''
            if t.kind == 'load':
                extra = f' max_outstanding={run.max_outstanding}' + (f' latency={m.latency}' if m.is_sram else '')
            if cache:
                extra += f' cache={cache[t.op]}'
            base, step = place[t.op]
            lines.append(f'{t.op} mem={t.kind} dimx={run.tokens} incx=1 ldx={step} startx=0 '
                         f'base=0x{base:x} region={region[t.op]}{extra}')
        (run_dir / 'io_config.txt').write_text('\n'.join(lines) + '\n')

        cmd = [str(self.dfsim), '--graph', str(w.mapped), '--mapped', '--orig-graph', str(w.orig),
               '--io-config', 'io_config.txt', '--stats', '--stats-out', 'stats.csv', '--quiet',
               '--max-cycles', str(run.max_cycles)]
        for r in regions:
            loads = [t for t in tiles if region[t.op] == r and t.kind == 'load']
            if loads:
                with open(run_dir / f'init_{r}.txt', 'w') as f:
                    for t in loads:
                        a, step = place[t.op]
                        f.writelines(f'{a + 4 * step * i:08X}:{v}\n' for i, v in enumerate(ref[t.op]))
                cmd += ['--mem-init', f'{r}=init_{r}.txt']
            if any(region[t.op] == r and t.kind == 'store' for t in tiles):
                cmd += ['--mem-dump', f'{r}=dump_{r}.txt']

        t0 = time.time()
        p = subprocess.run(cmd, cwd=run_dir, capture_output=True, text=True)
        wall = time.time() - t0
        (run_dir / 'dfsim.log').write_text(p.stdout + p.stderr)
        m_cycles = _CYCLES_RE.search(p.stdout)

        correct = 'no'
        if p.returncode == 0:
            correct = 'yes'
            for r in regions:
                stores = [t for t in tiles if region[t.op] == r and t.kind == 'store']
                if not stores:
                    continue
                dump = {}
                for l in open(run_dir / f'dump_{r}.txt'):
                    l = l.split('#')[0].strip()
                    if l:
                        a, d = l.split(':')
                        dump[int(a, 16)] = d.upper()
                for t in stores:
                    a, step = place[t.op]
                    if any(dump.get(a + 4 * step * i) != v.upper() for i, v in enumerate(ref[t.op])):
                        correct = 'no'

        tot = dict.fromkeys(('ld_issued', 'ld_outstanding_stall', 'ld_backend_stall', 'st_write',
                             'st_backend_stall'), 0)
        if (run_dir / 'stats.csv').exists():
            for row in csv.DictReader(open(run_dir / 'stats.csv')):
                n = lambda k: int(row[k] or 0)
                if row['kind'] == 'mem_load':
                    tot['ld_issued'] += n('mem_issued')
                    tot['ld_outstanding_stall'] += n('outstanding_stall')
                    tot['ld_backend_stall'] += n('backend_stall')
                elif row['kind'] == 'mem_store':
                    tot['st_write'] += n('mem_write')
                    tot['st_backend_stall'] += n('backend_stall')
        dram = [tuple(map(int, d)) for _, text in _REGION_RE.findall(p.stdout) for d in _DRAM_RE.findall(text)]
        links = [tuple(map(float, l)) for _, text in _CACHE_RE.findall(p.stdout) for l in _LINK_RE.findall(text)]
        sent = sum(r + wr for r, wr, _, _ in links)
        return {'regions': len(regions), 'n_caches': len(members), 'loads': len(w.loads), 'stores': len(w.stores), 'exit': p.returncode,
                'cycles': int(m_cycles.group(1)) if m_cycles else None, 'correct': correct,
                'wall_s': round(wall, 2), **tot,
                'dram_reads': sum(r for r, _ in dram) if dram else None,
                'dram_writes': sum(wr for _, wr in dram) if dram else None,
                'link_refused': int(sum(l[2] for l in links)) if links else None,
                'link_wait': round(sum((l[0] + l[1]) * l[3] for l in links) / sent, 3) if sent else None}


def grid(**axes):
    """Every combination of the given axes, as keyword dicts: grid(memory=[a, b], grouping=[g, h])."""
    names = list(axes)
    for values in product(*(axes[n] for n in names)):
        yield dict(zip(names, values))


def geomean(values):
    values = [v for v in values if v]
    return math.exp(sum(math.log(v) for v in values) / len(values)) if values else float('nan')


def write_csv(rows, path):
    columns = list(dict.fromkeys(k for row in rows for k in row))
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    with open(path, 'w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=columns)
        w.writeheader()
        w.writerows(rows)
