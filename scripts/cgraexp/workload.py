"""Mapped kernels as the harness sees them: their load/store tiles and where
the mapper put each one's IO pin."""
import re
import sys
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gen_fixed_ports import io_ops  # noqa: E402
from mem_sweep import mapped_pins  # noqa: E402

_LANE_RE = re.compile(r'^l(\d+)_(.+)$')


@dataclass(frozen=True)
class Tile:
    """One load/store tile: an IO op of the original DFG, mapped to a pin."""
    op: str       # original-DFG IO op name (what --io-config keys on)
    kind: str     # 'load' or 'store'
    side: str     # array edge of its IO pin: top, bottom, left, right
    pin: int      # pin index along that edge
    stream: str   # the op name without its l<lane>_ prefix (lane-replicated DFGs)
    lane: int     # 0 for an op without a lane prefix


@dataclass(frozen=True)
class Workload:
    """A mapped kernel: the mapped netlist plus the DFG it was mapped from."""
    name: str
    mapped: Path  # dfsim_mapped.dot
    orig: Path    # dfg_mapped_input.dot

    @classmethod
    def from_dir(cls, path, name=None):
        path = Path(path).resolve()
        return cls(name or path.name, path / 'dfsim_mapped.dot', path / 'dfg_mapped_input.dot')

    @property
    def tiles(self):
        return _tiles(self.mapped, self.orig)

    @property
    def loads(self):
        return [t for t in self.tiles if t.kind == 'load']

    @property
    def stores(self):
        return [t for t in self.tiles if t.kind == 'store']


@lru_cache(maxsize=None)
def _tiles(mapped, orig):
    ins, outs = io_ops(orig)
    pins = mapped_pins(mapped)
    missing = [op for op in ins + outs if op not in pins]
    if missing:
        raise ValueError(f'{mapped}: no IO pin found for {missing}')
    tiles = []
    for op in ins + outs:
        m = _LANE_RE.match(op)
        tiles.append(Tile(op, 'load' if op in ins else 'store', pins[op][0], pins[op][1],
                          m.group(2) if m else op, int(m.group(1)) if m else 0))
    return tuple(tiles)
