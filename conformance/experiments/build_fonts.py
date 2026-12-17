"""Reproduce the two OFL subsets from the pinned Noto CJK release."""

import argparse
from hashlib import sha256
import io
from pathlib import Path
from urllib.request import urlopen
import xml.etree.ElementTree as ET

import fontTools
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.otBase import USE_HARFBUZZ_REPACKER


ROOT = Path(__file__).resolve().parent
URL = "https://raw.githubusercontent.com/notofonts/noto-cjk/f8d157532fbfaeda587e826d4cd5b21a49186f7c/Sans/SubsetOTF"
PINNED = {"JP": "dff723ba59d57d136764a04b9b2d03205544f7cd785a711442d6d2d085ac5073",
          "SC": "faa6c9df652116dde789d351359f3d7e5d2285a2b2a1f04a2d7244df706d5ea9"}


def characters(tag):
    # Keep printable ASCII for mixed runs, metrics and changed test numbers.
    chars = set(range(32, 127))
    chars.update(map(ord, "水、。！？「」（）『』“”‘’—…ー" + ("縦書き横書き" if tag == "JP" else "")))
    source = ROOT / ("japanese" if tag == "JP" else "coast")
    for file in sorted(source.glob("*.xhtml")):
        doc = ET.parse(file)
        text = doc.findtext("{*}head/{*}title") + "".join(doc.find("{*}body").itertext())
        text += "".join(item.get("alt", "") for item in doc.iter())
        chars.update(ord(c) for c in text if c not in "\r\n\t")
    return chars


def compact(data, tag):
    font = TTFont(io.BytesIO(data), recalcTimestamp=False)
    font.cfg[USE_HARFBUZZ_REPACKER] = False
    options = subset.Options()
    options.layout_features = options.layout_scripts = ["*"]
    options.layout_closure = True
    options.name_IDs = options.name_languages = ["*"]
    options.notdef_outline = True
    options.ignore_missing_unicodes = False
    selected = characters(tag)
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=sorted(selected))
    subsetter.subset(font)
    family, name = f"Field {tag}", f"Field{tag}-Regular"
    for index, value in {1: family, 2: "Regular", 3: name + "-subset", 4: family + " Regular", 6: name}.items():
        font["name"].removeNames(nameID=index)
        font["name"].setName(value, index, 3, 1, 0x0409)
    cff = font["CFF "].cff
    cff.fontNames[0] = name
    top = cff.topDictIndex[0]
    top.FamilyName, top.FullName = family, family + " Regular"
    for i, entry in enumerate(top.FDArray):
        entry.FontName = f"{name}-FD{i}"
    out = io.BytesIO()
    font.save(out)
    result = TTFont(io.BytesIO(out.getvalue()))
    if not selected <= result.getBestCmap().keys() or not {"vhea", "vmtx", "VORG"} <= set(result.keys()):
        raise ValueError("Missing code points or vertical metrics")
    for table, features in (("GSUB", {"vert", "vrt2"}), ("GPOS", {"halt", "vhal"})):
        if not features <= {r.FeatureTag for r in result[table].table.FeatureList.FeatureRecord}:
            raise ValueError(f"Missing {table} features")
    return out.getvalue()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, help="Local originals for offline use")
    parser.add_argument("--check", action="store_true", help="Compare without overwriting files")
    parser.add_argument("--only", choices=PINNED)
    args = parser.parse_args()
    if fontTools.__version__ != "4.60.2":
        parser.error("Install fonttools==4.60.2 for reproducible output")
    for tag, digest in PINNED.items():
        if args.only and args.only != tag:
            continue
        filename = f"NotoSans{tag}-Regular.otf"
        if args.source_dir:
            data = (args.source_dir / filename).read_bytes()
        else:
            with urlopen(f"{URL}/{tag}/{filename}", timeout=60) as stream:
                data = stream.read(16 * 1024 * 1024)
        if sha256(data).hexdigest() != digest:
            raise ValueError(f"Source digest mismatch for {filename}")
        result = compact(data, tag)
        path = ROOT / "fonts" / f"Field{tag}-Regular.otf"
        if args.check:
            if result != path.read_bytes():
                raise ValueError(f"Rebuilt font differs from {path}")
        else:
            path.write_bytes(result)
        print(sha256(result).hexdigest(), path.relative_to(ROOT))
