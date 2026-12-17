# Hyphenation data

The UTF-8 files here are unchanged copies of `tex/patterns/txt/` from
[CTAN hyph-utf8, 2026-02-21](https://ctan.org/pkg/hyph-utf8).
The [downloaded archive](https://mirrors.ctan.org/language/hyph-utf8.zip)
had SHA-256 `ef3c55f7921eb6c1cdbacac2815c005a010473aed4f0c757040eab126a969b6b`.
The mirror URL follows new releases. Check the pinned hashes in this directory
with `shasum -a 256 -c SHA256SUMS`.

Each language has its own terms. Its `LICENSE.txt` includes the copyright and
permission notice extracted from `tex/patterns/tex/hyph-<tag>.tex`. The six TeX
source files were byte-checked against the
[pinned upstream revision](https://github.com/hyphenation/tex-hyphen/tree/f40b3eeec6df8a9a201836be2194828c779e71ca/hyph-utf8/tex/generic/hyph-utf8/patterns/tex).
Retain the notices in binary distributions. The native package staging script
copies them to `licenses/book-core/data/hyphenation/<tag>/LICENSE.txt`.

| Primary language | Data and notice | Terms used | Left / right minima | Exception file |
| --- | --- | --- | --- | --- |
| de | [de-1996](de-1996/LICENSE.txt) | MIT | 2 / 2 | — |
| en | [en-us](en-us/LICENSE.txt) | Kuiken permission notice | 2 / 3 | `hyph-en-us.hyp.txt` |
| es | [es](es/LICENSE.txt) | MIT/X11 | 2 / 2 | — |
| fr | [fr](fr/LICENSE.txt) | MIT | 2 / 2 | — |
| it | [it](it/LICENSE.txt) | MIT option | 2 / 2 | — |
| pt | [pt](pt/LICENSE.txt) | BSD-3-Clause | 2 / 3 | `hyph-pt.hyp.txt` |

CMake embeds the source bytes without a build-time download. The engine
builds one immutable Liang trie on first use of each language. It selects the
primary language case-insensitively, including in region and script tags.
Every English locale currently uses US spelling and every German locale uses
reformed spelling. Portuguese uses one shared table for Brazil and Portugal.

The engine compares the supported Latin alphabets in lowercase. It composes
base-plus-mark spellings from those alphabets for matching and preserves the
original UTF-8 offsets. Word and extended grapheme boundaries come from
libunibreak. An exception overrides all patterns, including a word listed
without any hyphens. Automatic breaks are suppressed for all-uppercase words,
words containing an explicit soft hyphen, unsupported character combinations
and words longer than 256 graphemes. The caller handles manual soft hyphens.

When updating data, verify the individual TeX headers again. Refresh the
notices, source checksums and minimum lengths together with the patterns and
exceptions, then run `book_core_hyphenation_test` and the native package test.
