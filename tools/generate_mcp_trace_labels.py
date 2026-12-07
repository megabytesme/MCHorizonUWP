"""Generate the allowlist of static GPU labels from an assembled source tree.

Dynamic labels are deliberately excluded because MCP diagnostics must not
return arbitrary application or user content. Review the resulting diff.
"""
import argparse
import json
import re
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", type=Path, help="Assembled pinned Horizon source root")
parser.add_argument("output", type=Path, help="Destination Rust source file")
args = parser.parse_args()
root = args.source / "crates/horizon-client-render/src"
if not root.is_dir():
    parser.error(f"renderer source is missing: {root}")
labels = {"unlabelled"}
pattern = re.compile(r'label: Some\("([^"\\]{1,96})"\)')
for path in root.rglob("*.rs"):
    labels.update(pattern.findall(path.read_text(encoding="utf-8")))
output = "// Static renderer labels from pinned upstream 0a875da; exclude dynamic user data.\n"
output += "pub(super) const LABELS: &[&str] = &[\n"
output += "".join("    " + json.dumps(label, ensure_ascii=False) + ",\n" for label in sorted(labels))
output += "];\n"
args.output.write_text(output, encoding="utf-8", newline="\n")
