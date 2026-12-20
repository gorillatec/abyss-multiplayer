"""Compare literal /Script function references to a private retail UE4SS object dump."""
import argparse
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CALL = r'(/Script/\w+\.\w+:\w+)'
LITERAL = re.compile(r'L"' + CALL + '"')
FUNCTION = re.compile(r'\bFunction ' + CALL + r'(?=\s|$)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dump', type=Path, required=True, help='Local UE4SS object dump')
    parser.add_argument('--source', type=Path, default=ROOT / 'src', help='Directory to scan')
    args = parser.parse_args()
    references = {}
    try:
        with args.dump.open(encoding='utf-8-sig') as stream:
            functions = {m[1] for line in stream if (m := FUNCTION.search(line))}
        for path in sorted(args.source.rglob('*')):
            if path.suffix not in {'.h', '.hpp', '.inc', '.cpp'} or not path.is_file():
                continue
            name = path.relative_to(args.source).as_posix()
            for line, text in enumerate(path.read_text(encoding='utf-8-sig').splitlines(), 1):
                for key in LITERAL.findall(text):
                    references.setdefault(key, []).append(f'{name}:{line}')
    except (OSError, UnicodeError):
        parser.error('Could not read the selected source or dump as UTF-8.')
    if not functions or not references:
        parser.error('No reflected functions or source references found. Check both inputs.')

    missing = sorted(references.keys() - functions)
    print(f'{len(references)} unique paths, {sum(map(len, references.values()))} references, {len(missing)} unresolved.')
    for key in missing:
        print(key, *references[key])
    return int(bool(missing))


if __name__ == '__main__':
    raise SystemExit(main())
