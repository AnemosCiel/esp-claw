"""Check only staged files. Never print matched content."""
import os
from pathlib import PurePosixPath
import re
import subprocess
import sys


def git(*args):
    return subprocess.check_output(["git", *args])


if git("branch", "--show-current").strip() in {b"main", b"master"} and os.getenv("ALLOW_MAIN_COMMIT") != "1":
    sys.exit("Commit on a feature branch.")

token = re.compile(rb"-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----|\bsk-[a-zA-Z0-9_-]{24,}"
                   rb"|(?:api_key|access_token|wifi_password)\s*['\"]?\s*[:=]\s*['\"][^'\"\r\n]{16,}['\"]", re.I)
for raw in git("diff", "--cached", "--name-only", "--diff-filter=ACMRT", "-z").split(b"\0"):
    if not raw:
        continue
    name = raw.decode("utf-8")
    base = PurePosixPath(name).name.lower()
    if base == ".env" or base.startswith(".env.") or base.endswith((".pem", ".key")):
        sys.exit(f"Review sensitive file: {name}")
    if int(git("cat-file", "-s", ":" + name)) > 5 * 1024 * 1024 and not name.startswith("Doc/04_releases/"):
        sys.exit(f"File exceeds 5 MiB: {name}")
    data = git("show", ":" + name)
    if b"\0" not in data and token.search(data):
        sys.exit(f"Possible credential in staged file: {name}")
