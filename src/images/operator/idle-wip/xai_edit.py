import base64, io, json, os, sys, urllib.request
from PIL import Image
src, prompt, out = sys.argv[1], sys.argv[2], sys.argv[3]
im = Image.open(src).convert("RGBA")
bg = Image.new("RGBA", im.size, (255,255,255,255)); bg.alpha_composite(im)
buf = io.BytesIO(); bg.convert("RGB").save(buf, "PNG")
url = "data:image/png;base64," + base64.b64encode(buf.getvalue()).decode()
body = {"model": "grok-imagine-image", "prompt": prompt, "n": 1, "response_format": "b64_json",
        "image": {"url": url, "type": "image_url"}}
req = urllib.request.Request("https://api.x.ai/v1/images/edits", json.dumps(body).encode(),
    {"Authorization": "Bearer " + os.environ["XAI_API_KEY"], "Content-Type": "application/json", "User-Agent": "xteink-sprites"})
try:
    data = json.load(urllib.request.urlopen(req, timeout=180))
except urllib.error.HTTPError as e:
    print(e.code, e.read().decode()[:800]); sys.exit(1)
Image.open(io.BytesIO(base64.b64decode(data["data"][0]["b64_json"]))).save(out)
print("ok", out)
