"""The memory-system side of a run: memory, coalescer, grouping, layout.

Groupings and layouts are named functions. The name is what identifies them
in result tables and in a run's cache key, so two different functions must
never share a name.
"""
from dataclasses import dataclass, field, replace
from pathlib import Path
from typing import Callable, Optional


def ramulator_channels(config, channels):
    """A Ramulator2 config (dict) with its one controller repeated per channel,
    as configs/ramulator_*_chN.py do (CacheLineInterleave channel mapper)."""
    ms = config['memory_system']
    if len(ms['controllers']) != 1:
        raise ValueError('channel expansion needs a single-controller base config')
    ms['controllers'] = ms['controllers'] * channels
    return config


@dataclass(frozen=True)
class Memory:
    """A backend for one region: SRAM (fixed latency) or a Ramulator2 config.

    channels > 1 derives a config from `config` with `expand(config_dict, n)`
    (default: ramulator_channels); the Runner writes it under its work dir."""
    name: str
    config: Optional[Path] = None  # Ramulator2 YAML; None = SRAM
    line_bytes: int = 64           # the standard's transaction size, used by a Coalescer
    latency: int = 1               # SRAM only: load latency in cycles
    channels: int = 1
    expand: Callable = field(default=ramulator_channels, compare=False, repr=False)

    def __post_init__(self):
        if self.config is not None:
            object.__setattr__(self, 'config', Path(self.config).resolve())

    @classmethod
    def sram(cls, latency=1, name='sram'):
        return cls(name, None, latency=latency)

    def with_channels(self, n):
        return replace(self, channels=n)

    @property
    def is_sram(self):
        return self.config is None


@dataclass(frozen=True)
class Coalescer:
    """dfsim's line coalescing in front of a region (src/line_timing_model.h).
    Defaults are dfsim's own."""
    line_buffer: int = 8
    line_misses: int = 32
    prefetch: int = 0
    write_lines: int = 8
    write_idle: int = 64

    def region_args(self, line_bytes):
        return (f'line_bytes={line_bytes} prefetch={self.prefetch} line_buffer={self.line_buffer} '
                f'line_misses={self.line_misses} write_lines={self.write_lines} write_idle={self.write_idle}')


@dataclass(frozen=True)
class CacheBudget:
    """One coalescer budget split over a run's caches in proportion to their
    tiles, so more, smaller caches hold the same total SRAM as one big one.
    Each cache gets at least the `min_*` values."""
    line_buffer: int = 256
    line_misses: int = 256
    write_lines: int = 32
    prefetch: int = 4
    write_idle: int = 64
    min_lines: int = 4
    min_write_lines: int = 2
    min_misses: Optional[int] = None  # lines in flight per cache at least; None = min_lines

    def share(self, tiles, total):
        part = lambda n, lo: max(lo, round(n * tiles / total))
        misses = self.min_lines if self.min_misses is None else self.min_misses
        return Coalescer(line_buffer=part(self.line_buffer, self.min_lines),
                         line_misses=part(self.line_misses, misses), prefetch=self.prefetch,
                         write_lines=part(self.write_lines, self.min_write_lines), write_idle=self.write_idle)


@dataclass(frozen=True)
class Link:
    """The link from a cache to its region's backend (src/link_arbiter.h).

    per_tiles: scale the link with its cache, one request per cycle per
    per_tiles tiles (rounded up), queue `queue` per unit of rate; otherwise
    every cache gets `rate` and `queue` as given."""
    latency: int = 1
    rate: int = 1    # requests per cycle, 0 = unlimited
    queue: int = 16
    per_tiles: Optional[int] = None

    def args(self, tiles=1):
        rate, queue = self.rate, self.queue
        if self.per_tiles:
            rate = -(-tiles // self.per_tiles)
            queue = self.queue * rate
        return f'link_latency={self.latency} link_rate={rate} link_queue={queue}'


@dataclass(frozen=True)
class Grouping:
    """Which tiles share a region: tile -> region name."""
    name: str
    region: Callable = None

    def __call__(self, tile):
        return self.region(tile)


SHARED = Grouping('shared', lambda t: 'mem')
RW_SPLIT = Grouping('rw_split', lambda t: 'rd' if t.kind == 'load' else 'wr')
BY_SIDE = Grouping('by_side', lambda t: t.side)
PRIVATE = Grouping('private', lambda t: 't_' + t.op)


def by_position(k):
    """Hardware clusters of k consecutive IO pins along one array edge (pin
    index // k), whether or not every pin carries a stream."""
    return Grouping(f'pos{k}', lambda t: f'{t.side}{t.pin // k}')


def by_stream(k):
    """The lanes of one stream in groups of k, wherever they were placed: the
    best case for line sharing, not a fixed hardware cluster."""
    return Grouping(f'stream{k}', lambda t: f'{t.stream}.{t.lane // k}')


@dataclass(frozen=True)
class Layout:
    """Where each stream lives: (tiles, tokens) -> {op: (first byte address, word step)}.

    per_region: lay out each region's tiles on their own, from address 0 of
    that region, as a runtime would place a cluster's data in its private
    memory; otherwise one layout over every tile (scripts/mem_sweep.py)."""
    name: str
    place: Callable = None
    per_region: bool = False

    def __call__(self, tiles, tokens):
        return self.place(tiles, tokens)

    def in_each_region(self):
        return replace(self, per_region=True)


def _pack(groups, tokens):
    """Arrays back to back, 4 KiB aligned; the lanes of one group interleaved."""
    place, base = {}, 0
    for group in groups:
        for lane, op in enumerate(group):
            place[op] = (base + 4 * lane, len(group))
        base += (tokens * len(group) * 4 + 4095) // 4096 * 4096
    return place


def _per_stream(tiles, tokens):
    return _pack([[t.op] for t in tiles], tokens)


def _lanes(tiles, tokens):
    groups = {}
    for t in tiles:
        groups.setdefault(t.stream, []).append((t.lane, t.op))
    return _pack([[op for _, op in sorted(g)] for g in groups.values()], tokens)


PER_STREAM = Layout('per-stream', _per_stream)
LANES = Layout('lanes', _lanes)
