"""Energy and energy-delay product of finished dfsim runs, from the counters
a run already prints (no change to timing).

    model = EnergyModel(cacti='/path/to/cacti')
    e = model.run_energy(run_dir)           # a Runner run directory
    e['total_pj'], e['edp_pj_ns'], e['notes']

Energy = sum(event count x energy per event) + sum(leakage power x time).
Components (pJ):
- DRAM, from the `dram power` part of a region's --stats line (the
  DfsimPower Ramulator2 plugin, src/ramulator_power_plugin.cpp):
  * IDD-based standards (DDR4): DRAMPower's equations per device x devices
    per rank (channel width / dq): ACT (IDD0-IDD3N) nRAS, PRE (IDD0-IDD2N) nRP
    per bank precharged, RD/WR (IDD4R/W-IDD3N) nBL, REFab (IDD5B-IDD3N) nRFC,
    background IDD3N while a bank is open or refreshing, IDD2N otherwise,
    plus the VPP terms. Interface (I/O, termination) energy is not in IDD and
    is `dram_io_pj_bit` per bit moved (None: not counted).
  * per-event standards (HBM2/HBM3): energy per activation and per bit read
    or written (core data movement + I/O); no background or refresh figure
    is available, so those are not counted (noted).
- On-chip SRAM, from CACTI 7 at `node_nm` and `device` (fully associative structures for
  the coalescer's line buffer, miss table and write-combining entries; a RAM
  for a scratchpad), per access plus leakage x run time. A coalescer serving
  N tiles is banked by line into min(N, lines/2) banks (rounded to powers of
  two), so its per-access energy and access time are those of one bank;
  bank conflicts are not in dfsim's timing.
- Link between a cache and its channel: `link_pj_bit` per bit moved (a
  stand-in for an interconnect, default 0).
- PEs: `pe_op_pj` per ALU firing (None: not counted; it is the same work
  in every memory configuration, so only its leakage x time would differ).
EDP = total energy x run time (pJ x ns).
"""
import hashlib
import json
import math
import re
import subprocess
from dataclasses import dataclass, field
from pathlib import Path

# Per-device currents (mA) and voltages (V). Sources are listed per entry.
DRAM_DEVICES = {
    'DDR4': dict(
        kind='idd', vdd=1.2, vpp=2.5,
        idd0=60.75, idd2n=38.25, idd3n=44.0, idd4r=184.5, idd4w=168.75, idd5b=118.0,
        ipp0=4.05, ipp2n=0.0, ipp3n=0.0, ipp4r=0.0, ipp4w=0.0, ipp5b=0.0,
        source='Micron 4Gb DDR4-2400 x8 datasheet values (DRAMSys configs/memspec/'
               'MICRON_4Gb_DDR4-2400_8bit_A.json); the simulated device is 8Gb x8, whose '
               'currents (IDD5B above all) are somewhat higher'),
    'HBM2': dict(
        kind='per_event', act_pj=909.0, core_pj_bit=1.51 + 1.17, io_pj_bit=0.80,
        source="O'Connor et al., Fine-Grained DRAM, MICRO 2017, Table 3 (HBM2: row activation "
               '909 pJ, pre-/post-GSA data movement 1.51/1.17 pJ/b, I/O 0.80 pJ/b at 50% activity)'),
}
DRAM_DEVICES['HBM3'] = dict(DRAM_DEVICES['HBM2'], source=DRAM_DEVICES['HBM2']['source']
                            + '; HBM2 figures used for HBM3 (lower voltage: likely an overestimate)')

_LINE_RE = re.compile(r'line coalescing \((\d+) B\): (\d+) reads -> (\d+) line reads \((\d+) merged in flight, '
                      r'(\d+) buffer hits, (\d+) prefetches\); (\d+) writes -> (\d+) line writes'
                      r'(?: \((\d+) accumulating\))?')
_LINK_RE = re.compile(r'link \([^)]*\): (\d+) reads, (\d+) writes')
_SPM_RE = re.compile(r'scratchpad \((\d+) banks, \d+-cycle\): (\d+) reads, (\d+) writes')
_POWER_RE = re.compile(r'dram power \((\w+)\): ([^;]*)')
_REGION_RE = re.compile(r'^Memory region (\S+): (.*)$', re.M)
_CACHE_RE = re.compile(r'^Memory cache (\S+) \(region (\S+)\): (.*)$', re.M)


def _pow2(n):
    return 1 << max(0, math.ceil(math.log2(max(1, n))))


class Cacti:
    """Runs CACTI 7 once per geometry and caches the result as JSON."""

    # CACTI device types (cell, periphery) per `device` setting.
    DEVICES = {'mixed': ('itrs-lstp', 'itrs-hp'), 'hp': ('itrs-hp', 'itrs-hp'), 'lstp': ('itrs-lstp', 'itrs-lstp')}

    def __init__(self, binary, cache_dir, node_nm=22, device='mixed'):
        self.binary = Path(binary).resolve()
        self.template = (self.binary.parent / 'cache.cfg').read_text()
        self.cache_dir = Path(cache_dir)
        self.cache_dir.mkdir(parents=True, exist_ok=True)
        self.node_nm = node_nm
        self.cell, self.periphery = self.DEVICES[device]

    def _cfg(self, size, block, assoc, bus, kind, search):
        s = self.template
        rep = {r'-size \(bytes\) \d+': f'-size (bytes) {size}',
               r'-block size \(bytes\) \d+': f'-block size (bytes) {block}',
               r'-associativity \d+': f'-associativity {assoc}',
               r'-UCA bank count \d+': '-UCA bank count 1',
               r'-technology \(u\) [\d.]+': f'-technology (u) {self.node_nm / 1000:.3f}',
               r'-cache type "\w+"': f'-cache type "{kind}"',
               r'-output/input bus width \d+': f'-output/input bus width {bus}',
               r'-Add ECC - "true"': '-Add ECC - "false"',
               r'-Print level \(DETAILED, CONCISE\) - "\w+"': '-Print level (DETAILED, CONCISE) - "CONCISE"',
               r'-exclusive write port 0': '-exclusive write port 0\n-search port ' + ('1' if search else '0'),
               r'-Data array cell type - "[\w-]+"': f'-Data array cell type - "{self.cell}"',
               r'-Tag array cell type - "[\w-]+"': f'-Tag array cell type - "{self.cell}"',
               r'-Data array peripheral type - "[\w-]+"': f'-Data array peripheral type - "{self.periphery}"',
               r'-Tag array peripheral type - "[\w-]+"': f'-Tag array peripheral type - "{self.periphery}"'}
        for k, v in rep.items():
            s, n = re.subn(k, v, s)
            assert n >= 1, k
        return s

    def query(self, size, block, assoc=0, bus=32, kind='cache'):
        """assoc 0: fully associative (with a search port). Returns energies in pJ,
        leakage in mW, access time in ns, and the size actually modelled (CACTI
        rejects some small arrays; the size is doubled until it accepts one)."""
        asked = size
        while True:
            cfg = self._cfg(size, block, assoc, bus, kind, assoc == 0)
            key = hashlib.sha256(cfg.encode()).hexdigest()[:20]
            path = self.cache_dir / f'{key}.json'
            if path.exists():
                r = json.loads(path.read_text())
            else:
                cfg_path = self.cache_dir / f'{key}.cfg'
                cfg_path.write_text(cfg)
                p = subprocess.run([str(self.binary), '-infile', str(cfg_path)], cwd=self.binary.parent,
                                   capture_output=True, text=True, timeout=3600)
                out = p.stdout + p.stderr
                num = lambda pat: (float(m.group(1)) if (m := re.search(pat + r'\s*([\d.eE+-]+)', out)) else None)
                r = {'ok': num(r'Access time \(ns\):') is not None,
                     'access_ns': num(r'Access time \(ns\):'), 'cycle_ns': num(r'Cycle time \(ns\):'),
                     'read_pj': (num(r'Total dynamic read energy per access \(nJ\):') or 0) * 1000,
                     'write_pj': (num(r'Total dynamic write energy per access \(nJ\):') or 0) * 1000,
                     'search_pj': (num(r'Total dynamic associative search energy per access \(nJ\):') or 0) * 1000,
                     'leak_mw': (num(r'Total leakage power of a bank \(mW\):') or 0)
                                + (num(r'Total gate leakage power of a bank \(mW\):') or 0)}
                if not r['ok']:
                    r['error'] = out.strip().splitlines()[-1] if out.strip() else 'no output'
                path.write_text(json.dumps(r))
            if r['ok']:
                return dict(r, size=size, asked=asked)
            if size > 64 * asked or size > (1 << 26):
                raise RuntimeError(f'CACTI rejects {asked} B (block {block}, assoc {assoc}): {r.get("error")}')
            size *= 2


@dataclass
class EnergyModel:
    cacti: str
    cacti_cache: str = None          # default: <cacti dir>/dfsim-cache
    node_nm: int = 22
    device: str = 'mixed'            # CACTI devices: 'mixed' (low-leakage cells, fast periphery), 'hp', 'lstp'
    dram_io_pj_bit: float = None     # DDR interface energy per bit; None: not counted
    link_pj_bit: float = 0.0
    pe_op_pj: float = None
    spm_bytes: dict = field(default_factory=dict)   # region -> scratchpad capacity (bytes)
    default_spm_bytes: int = 32768

    def __post_init__(self):
        cache = self.cacti_cache or Path(self.cacti).resolve().parent / 'dfsim-cache'
        self._cacti = Cacti(self.cacti, cache, self.node_nm, self.device)

    # --- per component -------------------------------------------------------
    def dram(self, standard, f, notes):
        dev = DRAM_DEVICES.get(standard)
        e = dict.fromkeys(('dram_act', 'dram_pre', 'dram_rdwr', 'dram_ref', 'dram_bg', 'dram_io'), 0.0)
        if dev is None:
            notes.add(f'no energy figures for {standard}')
            return e
        tck = f['t.tCK_ps'] / 1000.0
        bits = (f['rd'] + f['wr']) * f['tx'] * 8
        if dev['kind'] == 'idd':
            n = f['width'] // f['dq']  # devices per rank
            p = lambda idd, ipp: n * (dev['vdd'] * idd + dev['vpp'] * ipp)  # mW for all devices
            nbl = f.get('t.nBL', f.get('t.nBL_max', 0))
            nrfc = f.get('t.nRFC', f.get('t.nRFCab', 0))
            e['dram_act'] = f['act'] * p(dev['idd0'] - dev['idd3n'], dev['ipp0'] - dev['ipp3n']) * f['t.nRAS'] * tck
            e['dram_pre'] = f['pre'] * p(dev['idd0'] - dev['idd2n'], dev['ipp0'] - dev['ipp2n']) * f['t.nRP'] * tck
            e['dram_rdwr'] = (f['rd'] * p(dev['idd4r'] - dev['idd3n'], dev['ipp4r'] - dev['ipp3n'])
                              + f['wr'] * p(dev['idd4w'] - dev['idd3n'], dev['ipp4w'] - dev['ipp3n'])) * nbl * tck
            refs = sum(v for k, v in f.items() if k.startswith('ref.'))
            if any(k.startswith('ref.') and not k.endswith('ab') for k in f):
                notes.add('per-bank refresh priced as all-bank')
            e['dram_ref'] = refs * p(dev['idd5b'] - dev['idd3n'], dev['ipp5b'] - dev['ipp3n']) * nrfc * tck
            e['dram_bg'] = (f['active'] * p(dev['idd3n'], dev['ipp3n']) + f['idle'] * p(dev['idd2n'], dev['ipp2n'])) * tck
            if self.dram_io_pj_bit is None:
                notes.add('DDR I/O energy not counted')
            else:
                e['dram_io'] = bits * self.dram_io_pj_bit
        else:
            e['dram_act'] = f['act'] * dev['act_pj']
            e['dram_rdwr'] = bits * dev['core_pj_bit']
            e['dram_io'] = bits * dev['io_pj_bit']
            notes.add(f'{standard}: no background/refresh energy figure')
        return e

    def coalescer(self, geom, c, tiles, time_ns, notes):
        """geom: line_bytes, line_buffer, line_misses, write_lines; c: counters."""
        B, L = geom['line_bytes'], geom['line_buffer']
        banks = max(1, min(_pow2(tiles), _pow2(L) // 2))
        lines_per_bank = max(2, _pow2(L) // banks)
        word = self._cacti.query(lines_per_bank * B, B, 0, bus=32)
        line = self._cacti.query(lines_per_bank * B, B, 0, bus=B * 8)
        mshr = self._cacti.query(_pow2(geom['line_misses']) * 8, 8, 0, bus=64)
        wcb_word = self._cacti.query(_pow2(geom['write_lines']) * B, B, 0, bus=32)
        wcb_line = self._cacti.query(_pow2(geom['write_lines']) * B, B, 0, bus=B * 8)
        for q in (word, mshr, wcb_word):
            if q['size'] > q['asked']:
                notes.add(f'CACTI: {q["asked"]} B arrays modelled as {q["size"]} B')
        # accumulating stores are already counted as one read and one write
        dyn = c['reads'] * (word['search_pj'] + mshr['search_pj'] + word['read_pj'])
        dyn += c['line_reads'] * (mshr['write_pj'] + line['write_pj'])
        dyn += c['writes'] * (wcb_word['search_pj'] + wcb_word['write_pj'])
        dyn += c['line_writes'] * wcb_line['read_pj']
        leak = (banks * word['leak_mw'] + mshr['leak_mw'] + wcb_word['leak_mw']) * time_ns  # mW x ns = pJ
        return dyn, leak, max(word['access_ns'], mshr['access_ns'])

    def spm(self, region, banks, reads, writes, time_ns, notes, spm_bytes):
        size = spm_bytes.get(region)
        if size is None:
            size = self.default_spm_bytes
            notes.add(f'scratchpad {region}: capacity not given, {size} B assumed')
        bank = self._cacti.query(max(64, size // banks), 4, 1, bus=32, kind='ram')
        return (reads * bank['read_pj'] + writes * bank['write_pj'], banks * bank['leak_mw'] * time_ns,
                bank['access_ns'])

    # --- a run ---------------------------------------------------------------
    def run_energy(self, run_dir, cycles=None, clock_ns=None, spm_bytes=None):
        """A Runner run directory (io_config.txt) or a ProgramRunner one (system.txt
        plus one io file per launch; tiles are taken from the first launch's).
        spm_bytes: {region: capacity} for this run, over the model's own."""
        run_dir = Path(run_dir)
        log = (run_dir / 'dfsim.log').read_text()
        if (run_dir / 'io_config.txt').exists():
            io = self._parse_io((run_dir / 'io_config.txt').read_text())
        else:  # program mode
            io = self._parse_io((run_dir / 'system.txt').read_text())
            launches = sorted(run_dir.glob('io-*.txt'))
            if launches:
                io['tiles'] = self._parse_io(launches[0].read_text())['tiles']
        spm = dict(self.spm_bytes, **(spm_bytes or {}))
        notes = set()
        if cycles is None:
            m = re.search(r'^Cycles to drain[^:]*:\s*(\d+)', log, re.M)  # single runs
            m = m or re.search(r'(?:^|\s)cycles=(\d+)', log)                  # program mode
            cycles = int(m.group(1)) if m else 0
        if clock_ns is None:
            clock_ns = next((float(r['clock_ns']) for r in io['regions'].values() if 'clock_ns' in r), 1.0)
        time_ns = cycles * clock_ns
        e = dict.fromkeys(('dram_act', 'dram_pre', 'dram_rdwr', 'dram_ref', 'dram_bg', 'dram_io',
                           'sram_dyn', 'sram_leak', 'link', 'pe'), 0.0)
        access = 0.0
        for region, desc in _REGION_RE.findall(log):
            for std, fields in _POWER_RE.findall(desc):
                f = {k: int(v) for k, v in (t.split('=') for t in fields.split())}
                for k, v in self.dram(std, f, notes).items():
                    e[k] += v
            if 'dram transactions' in desc and 'dram power' not in desc:
                notes.add('no dram power line (run made before the DfsimPower plugin)')
            if (m := _LINE_RE.search(desc)) and region in io['regions']:
                tiles = sum(1 for t in io['tiles'] if t['region'] == region and not t.get('cache'))
                d, l, a = self.coalescer(self._geom(io['regions'][region]), self._counters(m), tiles, time_ns, notes)
                e['sram_dyn'] += d
                e['sram_leak'] += l
                access = max(access, a)
            if m := _SPM_RE.search(desc):
                d, l, a = self.spm(region, int(m.group(1)), int(m.group(2)), int(m.group(3)), time_ns, notes, spm)
                e['sram_dyn'] += d
                e['sram_leak'] += l
                access = max(access, a)
        for cache, region, desc in _CACHE_RE.findall(log):
            m = _LINE_RE.search(desc)
            if not m:
                continue
            tiles = sum(1 for t in io['tiles'] if t.get('cache') == cache)
            d, l, a = self.coalescer(self._geom(io['caches'][cache]), self._counters(m), tiles, time_ns, notes)
            e['sram_dyn'] += d
            e['sram_leak'] += l
            access = max(access, a)
            if lk := _LINK_RE.search(desc):
                e['link'] += (int(lk.group(1)) + int(lk.group(2))) * int(m.group(1)) * 8 * self.link_pj_bit
        if self.pe_op_pj is not None:
            ops = self._alu_firings(run_dir)
            e['pe'] = ops * self.pe_op_pj
        else:
            notes.add('PE energy not counted')
        dram = sum(v for k, v in e.items() if k.startswith('dram_'))
        total = sum(e.values())
        if access > clock_ns:
            notes.add(f'SRAM access {access:.2f} ns exceeds the {clock_ns} ns cycle')
        return dict({f'{k}_pj': round(v, 1) for k, v in e.items()}, dram_pj=round(dram, 1),
                    sram_pj=round(e['sram_dyn'] + e['sram_leak'], 1), total_pj=round(total, 1),
                    time_ns=time_ns, edp_pj_ns=total * time_ns, sram_access_ns=round(access, 3),
                    notes='; '.join(sorted(notes)))

    # --- parsing -------------------------------------------------------------
    @staticmethod
    def _kv(tokens):
        return dict(t.split('=', 1) for t in tokens if '=' in t)

    def _parse_io(self, text):
        io = {'regions': {}, 'caches': {}, 'tiles': []}
        for line in text.splitlines():
            line = line.split('#')[0].strip()
            if not line:
                continue
            tok = line.split()
            if tok[0] == 'region':
                io['regions'][tok[1]] = self._kv(tok[2:])
            elif tok[0] == 'cache':
                io['caches'][tok[1]] = self._kv(tok[2:])
            else:
                kv = self._kv(tok[1:])
                if kv.get('mem') in ('load', 'store'):
                    io['tiles'].append(kv)
        return io

    @staticmethod
    def _geom(args):
        g = lambda k, d: int(args.get(k, d))
        return dict(line_bytes=g('line_bytes', 64), line_buffer=g('line_buffer', 8), line_misses=g('line_misses', 32),
                    write_lines=g('write_lines', 8))

    @staticmethod
    def _counters(m):
        g = [int(x) if x else 0 for x in m.groups()]
        return dict(line_bytes=g[0], reads=g[1], line_reads=g[2], merged=g[3], buffer_hits=g[4], prefetches=g[5],
                    writes=g[6], line_writes=g[7], accumulates=g[8])

    @staticmethod
    def _alu_firings(run_dir):
        import csv
        path = Path(run_dir) / 'stats.csv'
        if not path.exists():
            return 0
        return sum(int(r['firing'] or 0) for r in csv.DictReader(open(path)) if r['kind'] == 'alu')
