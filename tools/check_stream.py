import urllib.request, io, re, hashlib
from PIL import Image

op = urllib.request.build_opener(urllib.request.ProxyHandler({}))
r = op.open('http://192.168.1.142/stream', timeout=20)
buf = b''
frames = []
while len(frames) < 40:
    c = r.read(4096)
    if not c:
        break
    buf += c
    while True:
        i = buf.find(b'--frame')
        if i < 0:
            break
        j = buf.find(b'--frame', i + 7)
        if j < 0:
            break
        part = buf[i:j]
        buf = buf[j:]
        m = re.search(rb'\r\n\r\n', part)
        head = part[:m.start()].decode(errors='replace').replace('\r\n', ' | ')
        d = part[m.end():]
        frames.append((head, d))
r.close()

print('收到 %d 帧' % len(frames))
print('第一帧头部:', frames[0][0][:120])
uniq = len({hashlib.md5(f[1]).hexdigest() for f in frames})
print('不同画面数: %d / %d  -> %s' % (uniq, len(frames), '动态变化' if uniq > len(frames) * 0.8 else '疑似卡帧'))
bad = 0
for _, d in frames:
    try:
        Image.open(io.BytesIO(d)).convert('RGB')
    except Exception:
        bad += 1
print('解码失败帧: %d' % bad)