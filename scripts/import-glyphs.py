#!/usr/bin/env python3
"""Writes libs/ui/ui/kit/lottie_state_glyphs.cpp from the glyph tool's Lottie files.

    scripts/import-glyphs.py [GLYPH_FOLDER]     (default: ~/Workspace/glyph_tool/glyphs)

The glyphs are drawn by ui/kit/state_glyph.*, which sets their slots by name: a slot it knows and the
file lacks is skipped, so a file can be redrawn freely as long as the slots keep their names."""
import json, os, sys

NAMES = [("audio", "Audio"), ("battery", "Battery"), ("network", "Network"), ("notification", "Notification"), ("clipboard", "Clipboard"), ("desktop", "Desktop"),
         ("bluetooth", "Bluetooth"), ("day-night", "DayNight"), ("lock", "Lock"), ("power", "Power"), ("switch-user", "SwitchUser"), ("tile-float", "TileFloat"),
         ("previous", "Previous"), ("next", "Next"), ("settings", "Settings"), ("more", "More"), ("apps-close", "AppsCloseState"), ("agent", "Agent")]
src = sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/Workspace/glyph_tool/glyphs")
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../libs/ui/ui/kit/lottie_state_glyphs.cpp")
text = "// Made by scripts/import-glyphs.py from the glyph tool's files: change them there.\n#include \"ui/kit/lottie_glyphs.hpp\"\n\nnamespace stillwater::ui::kit::lottie {\n"
for file, name in NAMES:
    with open(os.path.join(src, file + ".json"), encoding="utf-8") as f:
        doc = json.load(f)
    body = json.dumps(doc, separators=(",", ":"), ensure_ascii=True)
    assert ")json" not in body
    text += f"\nconst char k{name}Json[] = R\"json({body})json\";\nconst std::size_t k{name}Len = sizeof(k{name}Json) - 1;\n"
text += "\n}  // namespace stillwater::ui::kit::lottie\n"
with open(out, "w", encoding="utf-8") as f:
    f.write(text)
print(os.path.normpath(out), len(text), "bytes")
