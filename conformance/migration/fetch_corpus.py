#!/usr/bin/env python3
"""M0: fetch the public corpus listed in public_corpus.json and verify each file.

Only books whose licence explicitly allows redistribution are listed. The
files themselves are never committed: each run downloads into a directory
of its own and rejects any file whose SHA-256 differs from the manifest.

    python3 conformance/migration/fetch_corpus.py build-reference/m0/books/public
    python3 conformance/migration/fetch_corpus.py DIR --pin   # record new digests
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import sys
import time
from urllib.parse import urljoin
from urllib.request import Request, urlopen

HERE = Path(__file__).resolve().parent
MANIFEST = HERE / "public_corpus.json"
AGENT = "ReaderCore-conformance/1.0 (corpus fetch)"
LIMIT = 64 * 1024 * 1024


def get(url):
    with urlopen(Request(url, headers={"User-Agent": AGENT}), timeout=60) as response:
        data = response.read(LIMIT + 1)
        if len(data) > LIMIT:
            raise ValueError(f"{url}: larger than {LIMIT} bytes")
        return data


def download(url):
    data = get(url)
    if data[:2] == b"PK":
        return data
    # Standard Ebooks answers with a page whose meta refresh carries a
    # one-time download token, the same step a browser follows.
    match = re.search(rb'http-equiv="refresh"\s+content="\d+;\s*url=([^"]+)"', data)
    if not match:
        raise ValueError(f"{url}: neither an EPUB nor a download page")
    data = get(urljoin(url, match.group(1).decode().replace("&amp;", "&")))
    if data[:2] != b"PK":
        raise ValueError(f"{url}: download page did not lead to an EPUB")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dir", type=Path)
    parser.add_argument("--pin", action="store_true", help="write missing digests to the manifest")
    args = parser.parse_args()
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    args.dir.mkdir(parents=True, exist_ok=True)
    changed = False
    for book in manifest["books"]:
        target = args.dir / f"{book['id']}.epub"
        if not target.exists():
            target.write_bytes(download(book["url"]))
            time.sleep(1)
        actual = sha256(target.read_bytes()).hexdigest()
        if book.get("sha256") in (None, ""):
            if not args.pin:
                raise SystemExit(f"{book['id']}: no pinned digest, rerun with --pin after review")
            book["sha256"], changed = actual, True
        elif actual != book["sha256"]:
            target.unlink()
            raise SystemExit(f"{book['id']}: SHA-256 {actual} does not match the manifest")
        print(f"{book['id']}  {actual[:12]}  {book['license']}")
    if changed:
        MANIFEST.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    sys.exit(main())
