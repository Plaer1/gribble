"""Check the packaged website artwork modules against the isolated native loader."""
from io import BytesIO
from pathlib import Path
import re
import sys
from zipfile import ZipFile

source = Path(__file__).resolve().parents[3] / "Libraries/LibWeb/Page/WebsiteBackground.cpp"
loader = source.read_text()
modules = re.findall(r'\{ "([^"]+\.js)"sv, "([^"]+)"sv, (?:"([^"]+)"sv|\{\}) \}', loader)
assert modules and modules[-1][0] == "website-background.js"
allowed = set()
available_bindings = set()
with ZipFile(sys.argv[1]) as package, ZipFile(BytesIO(package.read("assets/share.zip"))) as assets:
    for name, bindings, path in modules:
        script = assets.read("share/Lagom/ladybird/about-pages/" + name).decode()
        for line in script.splitlines():
            if not line.startswith("import ") or line in allowed:
                continue
            assert f'module.file == "{name}"sv && line == "{line}"sv' in loader, (name, line)
            assert "nativeEmojiSprite" in available_bindings
        if path:
            allowed.add(f"import {{ {bindings} }} from '{path}';")
            available_bindings.update(bindings.split(", "))
print(f"Verified imports in {len(modules)} native website modules")
