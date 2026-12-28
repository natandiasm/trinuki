"""script.py <menu.cpp> <out.sh>: the preparation's shell script, as the engine's own menu carries it (prepare_script:
a raw string). It reads its folders from L, I, G, B, N and A, which our menu puts in its environment."""
import re, sys
from pathlib import Path

found = re.findall(r'R"SH\((.*?)\)SH"', Path(sys.argv[1]).read_text(encoding="utf-8"), re.S)
if len(found) != 1 or "libpreparation.so" not in found[0]:
    sys.exit("script.py: not the menu.cpp this was written for")
Path(sys.argv[2]).write_text(found[0], encoding="utf-8")
