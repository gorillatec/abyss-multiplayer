"""Screen the staged tree and optionally new commits without displaying matched values."""
import argparse
import re
import subprocess
from pathlib import PurePosixPath

PRIVATE = {".sav", ".log", ".dmp", ".pdb", ".pem", ".key", ".pfx", ".p12", ".zip"}
PATTERNS = {
    "local path": rb"(?<!\w)(?:[a-z]:[\\/]+(?!path[\\/]to\b)[^\\/<>:|*?\"'\r\n]+[\\/]|/(?:users|home|mnt|volumes)/[\w.-]+/)",
    "personal email": rb"(?<![\w.+-])(?!(?:noreply@github\.com|[\w.+-]+@users\.noreply\.github\.com|maintainers@abyss-multiplayer\.invalid)\b)[\w.+-]{1,64}@[\w.-]+\.[a-z]{2,}\b",
    "account ID": rb"\b7656119\d{10}\b",
    "credential": rb"-----BEGIN (?:[A-Z0-9 ]+ )?PRIVATE KEY-----|\b(?:gh[pousr]_|github_pat_|sk-proj-)[\w-]{16,}",
    "embedded secret": rb"""\b(?:password|api[_-]?key|access[_-]?token|secret|private_key)['"]?\s*[:=]\s*['"][\w./+=-]{10,}""",
}
RULES = {label: re.compile(pattern, re.I) for label, pattern in PATTERNS.items()}


def git(*args):
    return subprocess.check_output(["git", *args])


def screen(label, contents):
    if b"\0" in contents:
        print(f"{label} - binary file requires manual review")
        return 1
    findings = 0
    for reason, pattern in RULES.items():
        match = pattern.search(contents)
        if match:
            line = contents.count(b"\n", 0, match.start()) + 1
            print(f"{label}:{line} - {reason}")
            findings += 1
    return findings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--since", help="Also inspect all commits after this base through HEAD")
    args = parser.parse_args()
    trees = [("index", git("ls-files", "--stage", "--full-name", "-z", "--", ":/"))]
    findings = 0
    if args.since:
        base = git("rev-parse", "--verify", "--end-of-options", args.since + "^{commit}").decode().strip()
        for commit in git("rev-list", base + "..HEAD").decode().splitlines():
            findings += screen(commit[:10], git("cat-file", "commit", commit))
            trees.append((commit[:10], git("ls-tree", "--full-tree", "-rz", commit)))

    seen = set()
    with subprocess.Popen(["git", "cat-file", "--batch"], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        for source, entries in trees:
            for entry in entries.rstrip(b"\0").split(b"\0"):
                if not entry:
                    continue
                meta, raw = entry.split(b"\t", 1)
                mode, middle, last = meta.split()
                oid = middle if source == "index" else last
                if (raw, oid) in seen:
                    continue
                seen.add((raw, oid))
                name = raw.decode("utf-8", errors="replace")
                path = PurePosixPath(name.lower())
                if path.parts[:1] == ("promotion",) or path.parts[:2] == (".github", "workflows"):
                    print(f"{source} - release tooling is excluded from public source")
                    findings += 1
                    continue
                if any(pattern.search(raw) for pattern in RULES.values()):
                    print(f"{source} - potentially private filename withheld")
                    findings += 1
                    continue
                label = f"{source} {name}"
                if (mode == b"160000" or path.suffix in PRIVATE or path.name == "local.json"
                        or path.name.endswith(".local.json")
                        or (path.name.startswith(".env") and path.name != ".env.example")
                        or name.lower().startswith(("tests/temp/", "tests/combat_test/results/", "tests/local-playtest/"))):
                    print(f"{source} - private or external file requires manual review ({oid[:10].decode()})")
                    findings += 1
                    continue
                proc.stdin.write(oid + b"\n")
                proc.stdin.flush()
                _, kind, size = proc.stdout.readline().split()
                if kind != b"blob":
                    raise ValueError("Unexpected Git object type")
                findings += screen(label, proc.stdout.read(int(size)))
                if proc.stdout.read(1) != b"\n":
                    raise ValueError("Incomplete Git object")
        proc.stdin.close()
        if proc.wait():
            raise RuntimeError("Could not read all Git objects")
    print(f"Checked {len(seen)} file versions across {len(trees)} trees. Findings {findings}.")
    return int(bool(findings))


if __name__ == "__main__":
    raise SystemExit(main())
