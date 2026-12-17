#!/usr/bin/env python3
"""Build the three test-only subsets from pinned source fonts with fontTools 4.60.2."""

import argparse
import hashlib
import io
from pathlib import Path
from urllib.request import urlopen
import xml.etree.ElementTree as ET

import fontTools
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.otBase import USE_HARFBUZZ_REPACKER


HERE = Path(__file__).resolve().parent
CJK = "https://raw.githubusercontent.com/notofonts/noto-cjk/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/SubsetOTF"
ARABIC = "https://raw.githubusercontent.com/notofonts/noto-fonts/ffebf8c1ee449e544955a7e813c54f9b73848eac/hinted/ttf"
SOURCES = [
    ("SC", "zh-punctuation.xhtml", f"{CJK}/SC/NotoSansSC-Regular.otf",
     "faa6c9df652116dde789d351359f3d7e5d2285a2b2a1f04a2d7244df706d5ea9"),
    ("JP", "ja-vertical-ruby.xhtml", f"{CJK}/JP/NotoSansJP-Regular.otf",
     "dff723ba59d57d136764a04b9b2d03205544f7cd785a711442d6d2d085ac5073"),
    ("Arabic", "ar-numbers.xhtml", f"{ARABIC}/NotoSansArabic/NotoSansArabic-Regular.ttf",
     "ceea25b464a656dc3b26849bab9356740401af62aedf1bfa8b7f0d9b75925b1b"),
]


def rename(font, tag):
    family = f"Reader Test {tag}"
    full = family + " Regular"
    postscript = f"ReaderTest{tag}-Regular"
    names = font["name"]
    # Keep the original copyright, author and OFL records. Replace all
    # localized versions of family, full, unique and PostScript identifiers.
    for index, value in {1: family, 2: "Regular", 3: postscript + "-subset",
                         4: full, 6: postscript}.items():
        names.removeNames(nameID=index)
        names.setName(value, index, 3, 1, 0x0409)
    if "CFF " in font:
        cff = font["CFF "].cff
        top = cff.topDictIndex[0]
        cff.fontNames[0] = postscript
        top.FamilyName, top.FullName = family, full
        for i, entry in enumerate(top.FDArray):
            entry.FontName = f"{postscript}-FD{i}"


def build(data, tag, sample):
    font = TTFont(io.BytesIO(data), recalcTimestamp=False)
    font.cfg[USE_HARFBUZZ_REPACKER] = False
    body = ET.parse(HERE / sample).find("{*}body")
    chars = set("".join(body.itertext()).replace("\n", ""))
    if tag == "Arabic":
        chars -= set("RC")  # Latin booking reference uses Source Serif.
    else:
        chars.update("x0水")  # x-height, ch and full-width punctuation measurements.
    options = subset.Options()
    options.layout_features = ["*"]
    options.layout_scripts = ["*"]
    options.layout_closure = True
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    options.notdef_outline = True
    options.ignore_missing_unicodes = False
    builder = subset.Subsetter(options)
    builder.populate(unicodes=sorted(map(ord, chars)))
    builder.subset(font)
    rename(font, tag)
    target = io.BytesIO()
    font.save(target)
    check = TTFont(io.BytesIO(target.getvalue()))
    requirements = ({"GSUB": {"init", "medi", "fina", "rlig"}, "GPOS": {"mark", "mkmk"}}
                    if tag == "Arabic" else {"GSUB": {"vert", "vrt2"}, "GPOS": {"halt", "vhal"}})
    for table, tags in requirements.items():
        if table not in check:
            raise RuntimeError(f"{tag} lost {table}")
        if not tags <= {item.FeatureTag for item in check[table].table.FeatureList.FeatureRecord}:
            raise RuntimeError(f"{tag} lost required {table} features")
    if not set(map(ord, chars)) <= set(check.getBestCmap()):
        raise RuntimeError(f"{tag} lost required characters")
    return target.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, help="Use local upstream files instead of downloading")
    parser.add_argument("--check", action="store_true", help="Compare to committed assets without writing")
    args = parser.parse_args()
    if fontTools.__version__ != "4.60.2":
        parser.error("Install fonttools==4.60.2 for reproducible output")
    for tag, sample, url, digest in SOURCES:
        source = Path(url.rsplit("/", 1)[-1])
        if args.source_dir:
            data = (args.source_dir / source).read_bytes()
        else:
            with urlopen(url, timeout=60) as response:
                data = response.read(16 * 1024 * 1024)
        if hashlib.sha256(data).hexdigest() != digest:
            raise RuntimeError(f"Source font digest mismatch for {source}")
        result = build(data, tag, sample)
        output = HERE / "fonts" / f"ReaderTest{tag}-Regular{source.suffix}"
        if args.check:
            if result != output.read_bytes():
                raise RuntimeError(f"Rebuilt font differs from {output.name}")
        else:
            output.write_bytes(result)
        print(hashlib.sha256(result).hexdigest(), " fonts/" + output.name)


if __name__ == "__main__":
    main()
