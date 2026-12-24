"""Offline structure checks and a reader-render smoke test of every EPUB spine item."""

from hashlib import sha1, sha256
import json
from pathlib import Path
import posixpath
import re
import subprocess
import sys
import tempfile
import uuid
import xml.etree.ElementTree as ET
from zipfile import ZIP_STORED, ZipFile

sys.dont_write_bytecode = True
from build import build, NAME, CHAPTERS, FONTS, ROOT
sys.path.insert(0, str(ROOT / "typography"))
from source_map import mapped, original_text


KNOWN_WARNINGS = {
    "ja-vertical-ruby": {"Unsupported CSS value: -epub-writing-mode: vertical-rl",
                         "Unsupported CSS value: writing-mode: vertical-rl"},
}


def require(condition, label):
    if not condition:
        raise AssertionError(label)


def check_archive(book):
    with ZipFile(book) as z:
        first = z.infolist()[0]
        require(first.filename == "mimetype" and first.header_offset == 0 and
                first.compress_type == ZIP_STORED and not first.extra and
                z.read(first) == b"application/epub+zip", "Invalid EPUB mimetype")
        names = set(z.namelist())
        require(len(names) == len(z.namelist()) and z.testzip() is None, "Duplicate or corrupt entry")
        container = ET.fromstring(z.read("META-INF/container.xml"))
        opf = container.find("{*}rootfiles/{*}rootfile").attrib["full-path"]
        package = ET.fromstring(z.read(opf))
        require(package.get("version") == "3.0", "Expected an EPUB 3 package")
        items = package.findall("{*}manifest/{*}item")
        manifest = {item.attrib["id"]: item.attrib["href"] for item in items}
        require(len(items) == len(manifest), "Duplicate manifest ID")
        require({"EPUB/" + path for path in manifest.values()} ==
                names - {"mimetype", "META-INF/container.xml", opf}, "Incomplete manifest")
        spine = [manifest[item.attrib["idref"]] for item in package.find("{*}spine")]
        expected = [f"text/{Path(name).name}.xhtml" for name in CHAPTERS]
        require(spine == expected, "Reading order changed")
        nav, = [item for item in items if "nav" in item.get("properties", "").split()]
        contents = ET.fromstring(z.read("EPUB/" + nav.attrib["href"]))
        links = contents.findall(".//{*}nav[@{http://www.idpf.org/2007/ops}type='toc']//{*}a")
        require([link.get("href") for link in links] == spine, "TOC disagrees with spine")
        for path in FONTS.values():
            key = "EPUB/fonts/" + Path(path).name
            require(z.read(key) == (ROOT / path).read_bytes(), f"Changed embedded font {key}")

        def check_link(base, reference):
            path, _, fragment = reference.partition("#")
            key = posixpath.normpath(posixpath.join(posixpath.dirname(base), path)) if path else base
            require(key.startswith("EPUB/") and key in names, f"Unresolved {reference} in {base}")
            if fragment:
                root = ET.fromstring(z.read(key))
                require(any(e.get("id") == fragment for e in root.iter()), f"Unknown #{fragment} in {key}")

        for key in sorted(names):
            if key.endswith((".xhtml", ".svg")):
                for element in ET.fromstring(z.read(key)).iter():
                    for attr in ("href", "src"):
                        if attr in element.attrib:
                            check_link(key, element.attrib[attr])
            if key.endswith(".css"):
                for url in re.findall(r'url\("([^"]+)"\)', z.read(key).decode()):
                    check_link(key, url)


def check_render(exe, book):
    requested_faces = {"zh-punctuation": "ReaderTestSC-Regular.otf",
                       "ar-numbers": "ReaderTestArabic-Regular.ttf",
                       "ja-vertical-ruby": "ReaderTestJP-Regular.otf"}
    pages = 0
    for index, source in enumerate(CHAPTERS, 1):
        key = Path(source).name
        body = ET.parse(ROOT / (source + ".xhtml")).find("{*}body")
        expected = "".join("".join(body.itertext()).split())
        page = 1
        while True:
            stem = book.parent / f"{key}-{page}"
            png, report = stem.with_suffix(".png"), stem.with_suffix(".json")
            # No --font or CSS override. Require resolution through the
            # book's stylesheet even when the host has a similar default.
            subprocess.run([exe, book, "--spine", str(index), "--page", str(page),
                            "--output", png, "--json", report], check=True, cwd=book.parent, timeout=30)
            scene = json.loads(report.read_bytes())
            require(scene["chapter"] == f"EPUB/text/{key}.xhtml" and scene["spine"] == index and
                    scene["page"] == page, f"Bad spine or page for {key}")
            require(png.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"), f"Missing image {stem}")
            require(scene["glyphs"] and not scene["missingGlyphs"], f"Missing glyphs in {key}")
            require(set(scene["warnings"]) <= KNOWN_WARNINGS.get(key, set()), scene["warnings"])
            if page == 1:
                # Recover logical reading order from DOM offsets. Display
                # commands may be in visual order for bidi text and floats.
                logical = sorted(scene["text"], key=lambda t: (t["node"], t["begin"]))
                if key == "de-language":
                    mapping = mapped(scene, (ROOT / (source + ".xhtml")).read_bytes())
                    reading = "".join(original_text(mapping, t) for t in logical if t["node"])
                else:
                    reading = "".join(t["text"] for t in logical)
                actual = "".join(reading.split())
                require(actual == expected, f"Text changed in {key}")
                faces = {run["face"] for t in scene["text"] for run in t["runs"]}
                primary = requested_faces.get(key, "SourceSerif4-Regular.otf")
                require("book:EPUB/fonts/" + primary in faces and
                        all(face.startswith("book:EPUB/fonts/") for face in faces), (key, faces))
                if key == "tidepool":
                    require({image["src"] for image in scene["images"]} ==
                            {f"EPUB/images/{name}.svg" for name in ("shore", "hermit", "swell")},
                            "Unresolved external SVG")
                if key == "plate":
                    require(len(scene["pages"]) == 3 and len(scene["images"]) == 1,
                            "Unexpected plate pagination or missing inline SVG")
                if key == "fraction":
                    for num, den in (("3", "7"), ("2", "15")):
                        upper, = (t for t in logical if t["text"] == num)
                        lower, = (t for t in logical if t["text"] == den)
                        require(0 < upper["node"] < lower["node"] and
                                upper["y"] + upper["height"] < lower["y"] and
                                max(upper["x"], lower["x"]) < min(upper["x"] + upper["width"],
                                                                   lower["x"] + lower["width"]),
                                f"Missing stacked fraction {num}/{den}")
                if key == "notes":
                    require([link["href"] for link in scene["links"]] == ["#note"], "Missing note link")
            pages += 1
            if page == len(scene["pages"]):
                break
            require(page < len(scene["pages"]) <= 20, f"Unexpected page count for {key}")
            page += 1
    print(f"Verified {len(CHAPTERS)} chapters and {pages} pages with embedded fonts.")


def check_obfuscated_fonts(exe, book):
    # Apply the two EPUB font embedding schemes to private copies. Checking
    # the face key detects fallback even if the default font looks identical.
    font = "EPUB/fonts/SourceSerif4-Regular.otf"
    with ZipFile(book) as archive:
        resources = {name: archive.read(name) for name in archive.namelist()}
    identifier = ET.fromstring(resources["EPUB/package.opf"]).find(".//{*}identifier").text
    for kind, algorithm, key, count in (
        ("idpf", "http://www.idpf.org/2008/embedding", sha1(identifier.encode()).digest(), 1040),
        ("adobe", "http://ns.adobe.com/pdf/enc#RC", uuid.UUID(identifier).bytes, 1024),
    ):
        copy = book.with_name(kind + ".epub")
        data = bytearray(resources[font])
        for index in range(count):
            data[index] ^= key[index % len(key)]
        with ZipFile(copy, "w") as archive:
            for name, content in resources.items():
                archive.writestr(name, bytes(data) if name == font else content)
            archive.writestr("META-INF/encryption.xml",
                f'<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
                f'<EncryptedData xmlns="http://www.w3.org/2001/04/xmlenc#">'
                f'<EncryptionMethod Algorithm="{algorithm}"/>'
                f'<CipherData><CipherReference URI="{font}"/></CipherData>'
                f'</EncryptedData></encryption>')
        report = copy.with_suffix(".json")
        subprocess.run([exe, copy, "--json", report, "--output", copy.with_suffix(".png")],
                       check=True, cwd=book.parent, timeout=30)
        scene = json.loads(report.read_bytes())
        faces = {run["face"] for t in scene["text"] for run in t["runs"]}
        require("book:" + font in faces and not scene["missingGlyphs"], f"{kind} font fallback")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check.py /path/to/reader-render")
    with tempfile.TemporaryDirectory() as tmp:
        book = Path(tmp) / NAME
        data = build()
        require(data == build(), "The EPUB build was not deterministic")
        book.write_bytes(data)
        print(sha256(data).hexdigest(), NAME)
        check_archive(book)
        check_render(Path(sys.argv[1]).resolve(), book)
        check_obfuscated_fonts(Path(sys.argv[1]).resolve(), book)
