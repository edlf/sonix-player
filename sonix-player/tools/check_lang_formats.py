#!/usr/bin/env python3
"""
Checks that every translation keeps the printf placeholders of the English.

The player uses translated strings as format strings:

    snprintf(buf, sizeof(buf), tr("trackmenu_rg_gain_peak"), gain_db, peak);

so a translation whose placeholders differ from the English -- one missing,
one extra, %d where the English has %s, two swapped -- makes printf read the
wrong argument: garbage on screen, or a crash on a %s that meets a number.

For every key of every language file, the placeholders of the translation are
compared with those of English.ini, in order and by type (flags, width and
precision may differ: "%5.1f" and "%.2f" are both a double).

    error     the English has placeholders and the translation's differ
    warning   the English has none and the translation does: harmless while
              the key is only shown as text, a bug the day it is formatted
              ("30% geladen" reads as "% g", a double)

    python3 tools/check_lang_formats.py            the packer's language folders
    python3 tools/check_lang_formats.py DIR...     these folders instead

Exit status 1 when there is an error. The files are read the way
src/system/core/lang.c reads them: "key = value", split at the first '=',
lines starting with '#', ';' or '[' skipped.
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ASSETS = HERE.parent.parent / 'sonix-packer' / 'assets'

# A conversion: optional argument number, flags, width, precision, length
# modifier, type.
CONVERSION = re.compile(r"%(\d+\$)?[-+ #0']*(\*|\d+)?(?:\.(\*|\d*))?(hh|h|ll|l|L|z|j|t)?([diouxXeEfFgGaAcspn%])")

# Types printf reads the same argument for.
SAME = {'i': 'd', 'o': 'u', 'x': 'u', 'X': 'u', 'E': 'f', 'e': 'f', 'F': 'f', 'G': 'f', 'g': 'f', 'A': 'f', 'a': 'f'}


def read_ini(path):
    table = {}
    for raw in path.read_text(encoding='utf-8').splitlines():
        line = raw.strip()
        if not line or line[0] in '#;[' or '=' not in line:
            continue
        key, value = line.split('=', 1)
        table[key.strip()] = value.strip()
    return table


def placeholders(text):
    """The arguments a format string reads, as comparable tokens."""
    out = []
    for m in CONVERSION.finditer(text):
        position, width, precision, length, kind = m.groups()
        if kind == '%':
            continue
        token = (position or '') + ('*' if width == '*' else '') + ('.*' if precision == '*' else '')
        out.append(token + (length or '') + SAME.get(kind, kind))
    return out


def check(folder):
    english_path = folder / 'English.ini'
    if not english_path.is_file():
        print(f'{folder}: no English.ini', file=sys.stderr)
        return 1, 0
    english = read_ini(english_path)
    errors = warnings = 0

    for path in sorted(folder.glob('*.ini')):
        if path.name == 'English.ini':
            continue
        for key, value in read_ini(path).items():
            if key not in english:
                continue  # unknown keys are lang.c's business, not this check's
            want = placeholders(english[key])
            got = placeholders(value)
            if want == got:
                continue
            kind = 'error' if want else 'warning'
            if want:
                errors += 1
            else:
                warnings += 1
            print(f'{kind}: {path}: {key}\n'
                  f'    English: {english[key]!r}  {" ".join(want) or "-"}\n'
                  f'    here:    {value!r}  {" ".join(got) or "-"}')
    return errors, warnings


def main(argv):
    if any(a in ('-h', '--help') for a in argv):
        print(__doc__.strip())
        return 0
    folders = [Path(a) for a in argv] or sorted(ASSETS.glob('*/usr/resource/sonix/language'))
    if not folders:
        print(f'no language folders under {ASSETS}', file=sys.stderr)
        return 1

    errors = warnings = 0
    for folder in folders:
        e, w = check(folder)
        errors += e
        warnings += w
    print(f'{len(folders)} folder(s): {errors} error(s), {warnings} warning(s)')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
