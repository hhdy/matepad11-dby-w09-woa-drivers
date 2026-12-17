import struct
data = open(r'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-touch\dby_pen_frames_v18.bin', 'rb').read()
print('total len:', len(data), 'div8:', len(data)/8)
fs = len(data)//8
for i in range(8):
    off = i * fs
    hdr = data[off:off+24]
    idx = data.find(b'\xa5\x5a\x5a\xa5', off, off + fs)
    print(f'frame {i} off={off} hdr={hdr[:16].hex(" ")} magic_rel={idx-off if idx>=0 else -1}')
    if idx >= 0 and idx + 0xCB0 <= off + fs:
        sub = struct.unpack_from('<H', data, idx+4)[0]
        b1 = struct.unpack_from('<392H', data, idx+0x640)
        b2 = struct.unpack_from('<392H', data, idx+0x950)
        tail = data[idx+0xC90:idx+0xCB0]
        print(f'  sub={sub} b1=[{min(b1)}..{max(b1)}] b2=[{min(b2)}..{max(b2)}] sample1={b1[:6]} sample2={b2[:6]}')
        print(f'  tail@0xC90={tail.hex(" ")}')
