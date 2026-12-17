"""Build Mu-dby_w09.r67-pep-full.img = r65 baseline + COMPLETE elish PEP0.

Why this exists (r66 was incomplete):
  r66 transplanted only the `Device (PEP0)` body taken from a *trimmed* closure
  table, which lacks `Method (PEPH)`.  qcpep.sys calls PEPH at AddDevice and
  compares its return ("ACPI\\VEN_QCOM&DEV_2519") against its own device id;
  a missing PEPH => AE_NOT_FOUND => AddDevice fails with STATUS_NO_SUCH_DEVICE
  (Code 31).  This was confirmed two ways:
    * make_elish_k.py header: "PEP0.PEPH returns the PEP's own hardware ID ...
      qcpep compares it with its device ID and fails AddDevice with
      STATUS_NO_SUCH_DEVICE (code 31) on a mismatch."
    * qcpep.sys strings contain `\\_SB.PEP0#BWM0/1/2`, exact `BPMD`/`BSMD`, and
      `Invalid TLMMGPIO/RPMH commit/NPARESOURCE resource package` errors.

What elish actually defines (elish-DSDT.dsl, 103,746 lines):
  Device (PEP0)                      -> 982-3109   (_HID QCOM2519, _CID PNP0D80,
                                                    THTZ, _SUB, _CRS, Field ABD.ROP1,
                                                    GEPT/NPUR/INTR/STND/CTPM/PGDS/
                                                    PPPP(57)/PPPM/PRRP(27)/PPRR/FPMD/
                                                    DPRF/DMRF/MPRF/MMRF)
  Scope (_SB.PEP0) x15               -> up to 66,919, 63,016 lines total:
     PEPH (hw id) | DVMM/DVMP | APMD/APCC(562) | GPMD/G0MD..GLMD/GPCC(34,883)
     MPMD/MPCC | OPMD/OPCC | LPMD | BPMD/SDMD/BPCC/CPCC/FPCC/SDCC/LPCC(9,748)
     IPMD/IPSC | EWMD/WBRX/WBRC | PEMD/PEMC/PEMX/PEMH(2,932) | CPMX/CPXC(5,506)
     C0MD/C1MD/C2MD/CPC0..2(6,672) | (empty) | BSMD/BSRC(2,500)

Missing objects (TZ1..TZ99, AGR0, SVMJ, BSID) are declared External so the table
compiles; their bodies are never executed unless PEP asks for a thermal zone,
and DBY has no thermal-zone tree.  Everything else in r65 (WFBS/AUD0/DBBT/TP01/
USB0/SYSM ACPI0010+8xACPI0007/_LPI + MADT MSI frame) is preserved byte-for-byte.

Result: DSDT 283,112 B (r66 was 8,376 B), boot.img stays exactly 10,067,968 B.
"""
import hashlib
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build')
sys.path.insert(0, str(ROOT / 'entry_diag'))
import patch_dsdt_into_boot as pd  # noqa: E402

WORK = ROOT / 'dby-pep' / 'exp'
ELISH = ROOT / 'entry_diag' / 'elish-merge-r1' / 'in' / 'elish-DSDT.dsl'
R66 = ROOT / 'dby-pep' / 'r66-pep.dsl'
DSL_OUT = WORK / 'r67-full.dsl'
AML_OUT = WORK / 'r67-full.aml'
BASE_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r65-wifibus-audio.img'
OUT_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r67-pep-full.img'

lines = ELISH.read_text(encoding='utf-8', errors='replace').splitlines()


def match_brace(start, seq):
    depth = 0
    started = False
    for j in range(start, len(seq)):
        depth += seq[j].count('{') - seq[j].count('}')
        if '{' in seq[j]:
            started = True
        if started and depth == 0:
            return j
    return None


# --- collect Device(PEP0) + every Scope(_SB.PEP0) -----------------------------
i = next(k for k, l in enumerate(lines) if l.strip() == 'Device (PEP0)')
blocks = [(i, match_brace(i, lines))]
for k, l in enumerate(lines):
    if l.strip() in ('Scope (\\_SB.PEP0)', 'Scope (_SB.PEP0)'):
        blocks.append((k, match_brace(k, lines)))
blocks.sort()
seg = '\n'.join(l for s, e in blocks for l in lines[s:e + 1])
assert seg.count('Device (PEP0)') == 1 and 'Method (PEPH' in seg and 'Method (APMD' in seg

# --- strip r66's own (trimmed) Device(PEP0) -----------------------------------
r66 = R66.read_text(encoding='utf-8')
l66 = r66.splitlines()
p = next(k for k, l in enumerate(l66) if l.strip() == 'Device (PEP0)')
base_dsl = '\n'.join(l66[:p] + l66[match_brace(p, l66) + 1:])

# --- externals for objects DBY does not have ----------------------------------
nostr = re.sub(r'"[^"]*"', '""', seg)
refs = set(re.findall(r'\\_SB\.([A-Za-z0-9_]{3,4})(?![A-Za-z0-9_])', nostr))
existing = set(re.findall(r'^\s{4,8}(?:Device|Name)\s*\(\s*([A-Za-z0-9_]{3,4})', base_dsl, re.M))
missing = sorted(refs - existing - {'PEP0'})
ext = set()
for m in missing:
    ext.add(f'    External (\\_SB.{m}, DeviceObj)')
    for meth in sorted(set(re.findall(r'\\_SB\.' + re.escape(m) + r'\.([A-Za-z0-9_]{3,4})', nostr))):
        ext.add(f'    External (\\_SB.{m}.{meth}, MethodObj)')
ext.add('    External (\\_SB.BSID, MethodObj)')   # relative call inside PEP0
ext = sorted(ext)

db = re.search(r'DefinitionBlock \([^\n]*\n\{\n', base_dsl)
head_end = db.end()
anchor = base_dsl.rfind('\n    }\n}')
merged = base_dsl[:head_end] + '\n'.join(ext) + '\n' + base_dsl[head_end:anchor] + '\n' + seg + '\n' + base_dsl[anchor:]
DSL_OUT.write_text(merged, encoding='utf-8')

subprocess.run(['iasl', '-tc', str(DSL_OUT)], cwd=str(WORK), check=True)
aml = AML_OUT.read_bytes()
assert aml[:4] == b'DSDT' and sum(aml) % 256 == 0
for needle in (b'QCOM2519', b'QCOM2527', b'PEPH', b'APMD', b'DVMM', b'BSMD', b'BPMD',
               b'VEN_QCOM&DEV_2519', b'DBYP0001', b'DBYA0001', b'DBY6391', b'DBYT3652',
               b'ACPI0010', b'ACPI0007'):
    assert needle in aml, needle

out = pd.repack(BASE_IMG.read_bytes(), aml)
OUT_IMG.write_bytes(out)

print('DSL :', DSL_OUT, len(merged.encode('utf-8')), 'bytes')
print('AML :', len(aml), 'bytes  sha256', hashlib.sha256(aml).hexdigest())
print('IMG :', OUT_IMG, len(out), 'bytes')
print('IMG sha256', hashlib.sha256(out).hexdigest())
print('externals:', len(ext), '| PEP0 blocks:', len(blocks))
