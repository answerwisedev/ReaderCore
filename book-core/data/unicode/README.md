# Vertical orientation

`orientation.inc` is a compact range table derived from the
[Unicode 17 Vertical_Orientation data](https://www.unicode.org/Public/17.0.0/ucd/VerticalOrientation.txt)
under the [Unicode License](LICENSE.txt). To reproduce it, download the file
and run `python3 generate.py /path/to/VerticalOrientation.txt`. The generator
verifies the source digest. Rotated is the default for unlisted scalars.

The first scalar selects the orientation of a grapheme cluster. See
[Unicode vertical text layout](https://www.unicode.org/reports/tr50/).
The engine uses vertical shaping for upright and transformed glyphs.
A transformed-rotated character without a vertical substitution uses a
clockwise turn of its horizontal form.
