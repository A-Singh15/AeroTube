"""Checks that UI sources are English-only (no leftover i18n::tr() calls or Turkish UI literals).

    python tools/i18n_check.py [--strict]
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'src')

LIT = r'L"((?:[^"\\]|\\.)*)"'
TR_CALL = re.compile(r'\b(?:i18n::)?tr\(\s*((?:' + LIT + r'\s*)+)')
ANY_LIT = re.compile(LIT)
TURKISH = re.compile(r"[çğıöşüÇĞİÖŞÜ]|(?<!')\b(?:ve|ile|bir|için|yok|değil|şarkı|liste|ekle|kaldır|aç|kapat|sil|ara|Ara|Tamam|Vazgeç)\b")
SKIP_LINE = re.compile(r'ST_LOG_|static_assert|#include')

ESC = re.compile(r'\\(u[0-9a-fA-F]{4}|U[0-9a-fA-F]{8}|x[0-9a-fA-F]+|[0-7]{1,3}|.)')
SIMPLE = {'n': '\n', 't': '\t', 'r': '\r', '\\': '\\', '"': '"', "'": "'", '?': '?', 'a': '\a', 'b': '\b', 'f': '\f', 'v': '\v'}


def unescape(s):
    def rep(m):
        e = m.group(1)
        if e[0] in 'uUx':
            return chr(int(e[1:], 16))
        if e[0].isdigit():
            return chr(int(e, 8))
        return SIMPLE.get(e, e)
    return ESC.sub(rep, s)


def sources():
    for base in ('app', 'ui', 'core', 'spotify', 'youtube', 'player', 'audio', 'lyrics', 'musicbrainz', 'gfx', 'setup'):
        for dirpath, _, files in os.walk(os.path.join(SRC, base)):
            for f in sorted(files):
                if f.endswith(('.cpp', '.h', '.mm')):
                    yield os.path.join(dirpath, f)


def main():
    args = sys.argv[1:]
    leftover_tr = []
    turkish_lits = []
    for path in sources():
        rel = os.path.relpath(path, ROOT).replace('\\', '/')
        text = open(path, encoding='utf-8-sig').read()
        for m in TR_CALL.finditer(text):
            line_start = text.rfind('\n', 0, m.start()) + 1
            if text[line_start:m.start()].lstrip().startswith('//'):
                continue
            lineno = text.count('\n', 0, m.start()) + 1
            leftover_tr.append((rel, lineno))
        if not (rel.startswith('src/app/') or rel.startswith('src/ui/') or rel.startswith('src/player/') or rel.startswith('src/setup/')):
            continue
        for i, line in enumerate(text.split('\n')):
            if SKIP_LINE.search(line) or line.lstrip().startswith('//'):
                continue
            code = line.split('//', 1)[0]
            for m in ANY_LIT.finditer(code):
                s = unescape(m.group(1))
                if TURKISH.search(s):
                    turkish_lits.append((rel, i + 1, s))
    print(f'leftover tr() calls: {len(leftover_tr)}')
    for rel, ln in leftover_tr:
        print(f'   {rel}:{ln}')
    print(f'Turkish UI literals: {len(turkish_lits)}')
    for rel, ln, s in turkish_lits:
        print(f'   {rel}:{ln}: {s}')
    return 1 if ('--strict' in args and (leftover_tr or turkish_lits)) else 0


if __name__ == '__main__':
    sys.exit(main())
