import json, os, pathlib, sys, time
root=pathlib.Path(sys.argv[1]); n=int(sys.argv[2]); pad=int(sys.argv[3]) if len(sys.argv)>3 else 0
t0=time.perf_counter()
for d in (".nift","templates","public",".nift/public"):
    (root/d).mkdir(parents=True,exist_ok=True)
(root/".nift/config.json").write_text(json.dumps({"config":{
  "content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html",
  "default-template":"templates/template.html","build-threads":4,"incremental-mode":"modified",
  "optional-content": True}}))
(root/"templates/template.html").write_text('<div class="p">$[page.title]|@content</div>\n')
blob=bytearray()
blob += b'{"tracked":['
if pad: blob += b' '*pad
first=True
for i in range(n):
    if not first: blob += b','
    first=False
    e={"name":f"p/{i}","title":f"T{i}","template":"templates/template.html"}
    blob += json.dumps(e,separators=(",",":")).encode()
blob += b']}\n'
(root/".nift/tracked.json").write_bytes(blob)
print(f"generated {n} pages tracked.json={len(blob)} in {time.perf_counter()-t0:.2f}s")
