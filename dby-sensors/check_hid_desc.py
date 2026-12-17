import re

src = open('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-sensors/dby_hid_sns.c').read()
macros = {'HID_RPT_ACCEL': '1', 'HID_RPT_GYRO': '2', 'HID_RPT_MAG': '3', 'HID_RPT_ALS': '4', 'HID_RPT_ORIENT': '5'}
m_feat = re.search(r'#define HID_SNS_FEATURE_PROPS\(cs_lo, cs_hi\)(.*?)\n\n', src, re.S).group(1).replace('\\\n', ' ')
m_in = re.search(r'#define HID_SNS_INPUT_HDR(.*?)\n\n', src, re.S).group(1).replace('\\\n', ' ')
desc_txt = re.search(r'static const UCHAR g_SensorHidDesc\[\] = \{(.*?)\};', src, re.S).group(1)
desc_txt = re.sub(r'/\*.*?\*/', '', desc_txt, flags=re.S)
desc_txt = re.sub(r'HID_SNS_FEATURE_PROPS\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(0x[0-9A-Fa-f]+)\s*\)',
                  lambda m: m_feat.replace('cs_lo', m.group(1)).replace('cs_hi', m.group(2)), desc_txt)
desc_txt = desc_txt.replace('HID_SNS_INPUT_HDR', m_in)
for k, v in macros.items():
    desc_txt = desc_txt.replace(k, v)
raw = [int(x, 0) for x in re.findall(r'0x[0-9A-Fa-f]+|\b\d+\b', desc_txt)]
print(f"Total descriptor bytes: {len(raw)}")

i = 0; depth = 0; rpt_id = 0; rsize = 0; rcount = 0; uexp = 0; lmin = 0; lmax = 0
bits_in = {}; bits_feat = {}
usages = []
while i < len(raw):
    b = raw[i]; i += 1
    sz = b & 3
    if sz == 3: sz = 4
    typ = (b >> 2) & 3
    tag = (b >> 4) & 0xF
    val = int.from_bytes(bytes(raw[i:i+sz]), 'little', signed=False)
    sval = int.from_bytes(bytes(raw[i:i+sz]), 'little', signed=True) if sz else 0
    i += sz
    if typ == 0:
        if tag == 0xA:
            print(f"  {'  '*depth}COLLECTION(type={val:#x}) usages={[hex(u) for u in usages]}")
            depth += 1; usages = []
        elif tag == 0xC:
            depth -= 1; assert depth >= 0, f"Negative depth at {i}"
            usages = []
        elif tag == 0x8:
            bits_in[rpt_id] = bits_in.get(rpt_id, 0) + rsize * rcount
            if rsize >= 16:
                print(f"    IN  id={rpt_id} usages={[hex(u) for u in usages]} size={rsize} cnt={rcount} lmin={lmin} lmax={lmax} uexp={uexp}")
            usages = []
        elif tag == 0xB:
            bits_feat[rpt_id] = bits_feat.get(rpt_id, 0) + rsize * rcount
            usages = []
    elif typ == 1:
        if tag == 0x1: lmin = sval
        elif tag == 0x2: lmax = sval
        elif tag == 0x5: uexp = (val - 16) if val >= 8 else val
        elif tag == 0x7: rsize = val
        elif tag == 0x8: rpt_id = val
        elif tag == 0x9: rcount = val
    elif typ == 2:
        if tag == 0x0: usages.append(val)

print(f"Final collection depth: {depth} (must be 0)")
expected_in = {1: 9, 2: 9, 3: 10, 4: 7, 5: 12}
expected_feat = {1: 9, 2: 9, 3: 9, 4: 9, 5: 9}
for rid in range(1, 6):
    in_b = 1 + bits_in.get(rid, 0) // 8
    ft_b = 1 + bits_feat.get(rid, 0) // 8
    assert bits_in.get(rid, 0) % 8 == 0 and bits_feat.get(rid, 0) % 8 == 0
    ok_in = (in_b == expected_in[rid])
    ok_ft = (ft_b == expected_feat[rid])
    print(f"Report ID {rid}: Feature={ft_b}B (exp {expected_feat[rid]}B, {'OK' if ok_ft else 'FAIL'}) | Input={in_b}B (exp {expected_in[rid]}B, {'OK' if ok_in else 'FAIL'})")
