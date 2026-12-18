"""確認済みの競合解決だけを、リベース中のインデックスに反映する。"""
import base64
import gzip
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys


def git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()


def require(ok):
    if not ok:
        sys.exit("Resolution does not match the current conflict")


old, base = sys.argv[1:]
require(git("rev-parse", "REBASE_HEAD") == old and git("rev-parse", "HEAD") == base)
raw = base64.b64decode(os.environ["RESOLUTION"], validate=True)
with gzip.GzipFile(fileobj=io.BytesIO(raw)) as stream:
    data = json.loads(stream.read(600001))
require(data["old"] == old and data["base"] == base)
paths = {}
for line in git("ls-files", "-u").splitlines():
    mode, blob, stage, name = line.split(maxsplit=3)
    require(mode == "100644" and re.fullmatch(r"^(internal/gui/|macos/)[a-zA-Z0-9_./-]+[.](go|c|h|plist|m|mm)$", name) and ".." not in name)
    paths.setdefault(name, set()).add(stage)
require(0 < len(paths) <= 12 and set(paths) == set(data["files"]))
for name, stages in paths.items():
    require(stages == {"1","2","3"} and Path(name).is_file() and not Path(name).is_symlink())
    content = base64.b64decode(data["files"][name], validate=True)
    require(0 < len(content) < 400000 and b"\0" not in content)
    require(not re.search(r"^(?:<{7}|={7}|>{7}|\|{7})", content.decode(), re.M))
    Path(name).write_bytes(content)
subprocess.run(["git", "add", "--", *paths], check=True)
subprocess.run(["git", "diff", "--cached", "--check", "--", *paths], check=True)
