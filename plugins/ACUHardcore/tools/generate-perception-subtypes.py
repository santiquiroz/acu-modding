from pathlib import Path
import re

plugin_dir = Path(__file__).resolve().parents[1]
repo_root = plugin_dir.parents[1]
source = repo_root / "src" / "ACUFixes" / "CommonLibACU" / "ACU-RE" / "inc" / "ACU" / "DangerEvent.h"
target = plugin_dir / "src" / "PerceptionSubtypes.inc"

text = source.read_text(encoding="utf-8")
enum_body = text.split("enum SubType : uint32", 1)[1].split("};", 1)[0]
names = re.findall(r"^\s*(SubType_[A-Za-z0-9_]+)\s*=", enum_body, re.MULTILINE)
if len(names) != 235:
    raise SystemExit(f"Expected 235 SubType values, found {len(names)}")
target.write_text("".join(f"DangerEvent::{name},\n" for name in names), encoding="utf-8")