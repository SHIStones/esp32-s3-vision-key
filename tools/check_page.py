import urllib.request, re

op = urllib.request.build_opener(urllib.request.ProxyHandler({}))
h = op.open('http://192.168.1.142/', timeout=10).read().decode(errors='replace')
for m in re.finditer(r'<img[^>]*>', h):
    print('IMG:', m.group(0))
for m in re.finditer(r'["\'](/?stream[^"\']*|/?snapshot[^"\']*)["\']', h):
    print('REF:', m.group(1))
j = op.open('http://192.168.1.142/snapshot', timeout=15).read()
print('snapshot:', len(j), 'SOI', j[:2].hex(), 'EOI', j[-2:].hex())