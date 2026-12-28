"""font.py <shared_font.py> <Japanese font> <out.bin>: the stand-in for the console's shared font, made when the APK is
built (ctrnative's tools/shared_font.py draws it with Pillow and a Windows font; an Android device has neither)."""
import runpy, sys
from pathlib import Path

script, font, out = sys.argv[1:]
tool = runpy.run_path(script)
tool["glyphs"].__globals__["host_font"] = lambda: Path(font)
data, count = tool["build"]()
Path(out).write_bytes(data)
print(f"{out}: {count} characters, {len(data)} bytes")
