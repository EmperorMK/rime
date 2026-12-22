#!/usr/bin/env python3
"""Random-input / mutation fuzzer for `rime check` under ASan+UBSan.

Generates mutated Rime programs from the repository corpus (plus random token
soup) and runs `build/rime-san check <file>` on each, flagging crashes,
timeouts, and sanitizer reports. Failing inputs are saved for reproduction.

Usage: python3 tests/fuzz_check.py [--iters N] [--seed S] [--timeout SEC]
"""
import argparse
import glob
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RIME_SAN = os.path.join(ROOT, "build", "rime-san")

TOKENS = [
    "fn", "pub", "let", "var", "if", "else", "while", "for", "return", "match",
    "struct", "enum", "trait", "impl", "use", "mod", "region", "scope", "spawn",
    "inout", "mut", "as", "true", "false", "comptime", "extern", "unsafe", "self",
    "i32", "i64", "u8", "f64", "str", "bool", "unit", "Task", "Channel", "AtomicI64",
    "Region", "Ref", "Option", "Result", "Some", "None", "Ok", "Err",
    "main", "foo", "x", "y", "0", "1", "42", "3.14", "\"s\"", "\"\\n\\u{1}\"",
    "{", "}", "(", ")", "[", "]", "<", ">", ":", ";", ",", ".", "=", "==", "!=",
    "+", "-", "*", "/", "%", "&", "|", "!", "?", "=>", "->", "::", "_", "#",
    " ", "\n", "\t", "\u00e9", "\U0001f600",
]


def gen_token_soup(rng, n):
    return "".join(rng.choice(TOKENS) for _ in range(n))


def mutate(rng, text):
    if not text:
        return gen_token_soup(rng, rng.randint(1, 40))
    op = rng.randrange(8)
    if op == 0:  # delete a slice
        i = rng.randrange(len(text))
        j = min(len(text), i + rng.randint(1, 80))
        return text[:i] + text[j:]
    if op == 1:  # insert a slice of itself
        i = rng.randrange(len(text))
        j = min(len(text), i + rng.randint(1, 80))
        k = rng.randrange(len(text) + 1)
        return text[:k] + text[i:j] + text[k:]
    if op == 2:  # replace one char with a random token
        i = rng.randrange(len(text))
        return text[:i] + rng.choice(TOKENS) + text[i + 1:]
    if op == 3:  # truncate
        return text[:rng.randrange(len(text) + 1)]
    if op == 4:  # duplicate a line
        lines = text.splitlines(keepends=True)
        if not lines:
            return text
        ln = rng.choice(lines)
        pos = rng.randrange(len(lines) + 1)
        lines.insert(pos, ln)
        return "".join(lines)
    if op == 5:  # splice two token soups / file slices
        i = rng.randrange(len(text))
        return text[:i] + gen_token_soup(rng, rng.randint(1, 20))
    if op == 6:  # shuffle lines
        lines = text.splitlines(keepends=True)
        rng.shuffle(lines)
        return "".join(lines)
    # deep nesting burst
    depth = rng.randint(1, 700)
    ch = rng.choice(["(", "{", "[", "\"", "if ", "fn "])
    close = {"(": ")", "{": "}", "[": "]", "\"": "\"", "if ": "", "fn ": ""}[ch]
    return ch * depth + text[:200] + close * depth


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--iters", type=int, default=300)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=5.0)
    args = ap.parse_args()

    if not os.path.exists(RIME_SAN):
        print(f"error: sanitizer binary not found at {RIME_SAN}", file=sys.stderr)
        return 2
    corpus_paths = sorted(
        glob.glob(os.path.join(ROOT, "tests", "integration", "*.rime")) +
        glob.glob(os.path.join(ROOT, "examples", "*.rime")) +
        glob.glob(os.path.join(ROOT, "stdlib", "**", "*.rime"), recursive=True)
    )
    corpus = [open(p, "rb").read().decode("utf-8", "replace") for p in corpus_paths]
    if not corpus:
        corpus = ["pub fn main() -> i32 { return 0 }\n"]

    rng = random.Random(args.seed)
    tmpdir = tempfile.mkdtemp(prefix="rime_fuzz_")
    crashes = []
    timeouts = []
    sanitizer_hits = []
    codes = {}
    for it in range(args.iters):
        if rng.random() < 0.25:
            text = gen_token_soup(rng, rng.randint(1, 200))
        else:
            text = rng.choice(corpus)
            for _ in range(rng.randint(1, 4)):
                text = mutate(rng, text)
        path = os.path.join(tmpdir, f"case_{it}.rime")
        with open(path, "wb") as f:
            f.write(text.encode("utf-8", "replace"))
        try:
            r = subprocess.run([RIME_SAN, "check", path], capture_output=True,
                                timeout=args.timeout)
        except subprocess.TimeoutExpired:
            saver = os.path.join(tmpdir, f"timeout_{it}.rime")
            os.replace(path, saver)
            timeouts.append((it, saver))
            continue
        out = (r.stdout + r.stderr).decode("utf-8", "replace")
        codes[r.returncode] = codes.get(r.returncode, 0) + 1
        san = any(m in out for m in (
            "AddressSanitizer", "UndefinedBehaviorSanitizer", "runtime error:",
            "SUMMARY: ", "SEGV", "ABORTING", "LeakSanitizer"))
        if r.returncode < 0 or r.returncode >= 128:
            saver = os.path.join(tmpdir, f"crash_{it}.rime")
            os.replace(path, saver)
            crashes.append((it, r.returncode, saver, out[:600]))
        elif san:
            saver = os.path.join(tmpdir, f"san_{it}.rime")
            os.replace(path, saver)
            sanitizer_hits.append((it, r.returncode, saver, out[:600]))
        else:
            os.remove(path)
    print(f"iterations: {args.iters} seed: {args.seed} tmp: {tmpdir}")
    print(f"exit codes: {dict(sorted(codes.items()))}")
    print(f"crashes: {len(crashes)} timeouts: {len(timeouts)} sanitizer_hits: {len(sanitizer_hits)}")
    for it, rc, path, out in crashes[:10]:
        print(f"--- CRASH iter={it} rc={rc} file={path}")
        print(out)
    for it, rc, path, out in sanitizer_hits[:10]:
        print(f"--- SANITIZER iter={it} rc={rc} file={path}")
        print(out)
    for it, path in timeouts[:10]:
        print(f"--- TIMEOUT iter={it} file={path}")
    if crashes or timeouts or sanitizer_hits:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
