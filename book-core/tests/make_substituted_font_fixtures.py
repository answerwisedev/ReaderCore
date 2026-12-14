#!/usr/bin/env python3
"""Generate CC0 rectangle-glyph fixtures; requires fontTools only when regenerating."""
from pathlib import Path
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString

root = Path(__file__).parent / 'fixtures'
# Unicode marks and RTL letters; their glyph names/geometry encode spacing Han.
points = list(range(0x0300, 0x0318)) + [0x05D0, 0x05D1, 0x0639, 0x08CE]
for kind in ['substituted-cjk', 'ordinary-marks', 'sparse-substitution', 'opentype-marks']:
    names = ['.notdef', 'space', 'a', 'b', 'uni79D1']
    names += [f'uni{0x4E00+i:04X}' if kind != 'ordinary-marks' and (kind != 'sparse-substitution' or i == 0) else f'mark{i}' for i in range(len(points))]
    names += ['uniFF09' if kind != 'ordinary-marks' else 'punct']
    fb = FontBuilder(1000, isTTF=True)
    fb.setupGlyphOrder(names)
    fb.setupCharacterMap({32: 'space', 97: 'a', 98: 'b', 0x79D1: 'uni79D1', **dict(zip(points, names[5:])), 0x1BAD: names[-1]})
    glyphs = {}
    for name in names:
        pen = TTGlyphPen(None)
        if name != 'space':
            pen.moveTo((50, 0)); pen.lineTo((950, 0)); pen.lineTo((950, 850)); pen.lineTo((50, 850)); pen.closePath()
        glyphs[name] = pen.glyph()
    fb.setupGlyf(glyphs)
    fb.setupHorizontalMetrics({name: (1000, 50) for name in names})
    fb.setupHorizontalHeader(ascent=900, descent=-100)
    fb.setupNameTable({'familyName': 'BookCore Synthetic ' + kind, 'styleName': 'Regular', 'uniqueFontIdentifier': kind, 'fullName': kind, 'psName': kind, 'version': 'Version 1.0', 'licenseDescription': 'CC0 1.0: generated rectangle glyph fixture'})
    fb.setupOS2(sTypoAscender=900, sTypoDescender=-100, usWinAscent=900, usWinDescent=100)
    fb.setupPost()
    fb.font['head'].created = fb.font['head'].modified = 3406620153
    if kind == 'opentype-marks':
        addOpenTypeFeaturesFromString(fb.font, 'feature liga { sub a b by a; } liga;')
    fb.save(root / (kind + '.ttf'))

# Pure OpenType CBDT/CBLC bitmap strike; original CC0 pixels and tables.
from pathlib import Path
import struct,zlib
from fontTools.ttLib import TTFont,newTable
from fontTools.ttLib.tables import E_B_L_C_,C_B_D_T_
from fontTools.ttLib.tables.BitmapGlyphMetrics import SmallGlyphMetrics
f=TTFont(root/'ordinary-marks.ttf');f.recalcTimestamp=False
# Keep the common CC0 cmap/name tables, but supply a pure 32px CBDT strike.
for tag in ['glyf','loca']:del f[tag]
f['maxp'].tableVersion=0x00005000
for name_id in [1,3,4,6]: f['name'].setName('BookCoreFixedStrike',name_id,3,1,0x409)
cbdt=newTable('CBDT');cbdt.version=3.0;cbdt.strikeData=[{}]
cblc=newTable('CBLC');cblc.version=3.0;cblc.strikes=[E_B_L_C_.Strike()]
st=cblc.strikes[0];bs=st.bitmapSizeTable
for key,value in dict(colorRef=0,ppemX=32,ppemY=32,bitDepth=32,flags=1).items():setattr(bs,key,value)
for name in ['hori','vert']:
 metric=E_B_L_C_.SbitLineMetrics()
 for key,value in dict(ascender=26,descender=-6,widthMax=32,caretSlopeNumerator=1,caretSlopeDenominator=0,caretOffset=0,minOriginSB=0,minAdvanceSB=0,maxBeforeBL=26,minAfterBL=-6,pad1=0,pad2=0).items():setattr(metric,key,value)
 setattr(bs,name,metric)
def chunk(name,data):return struct.pack('>I',len(data))+name+data+struct.pack('>I',zlib.crc32(name+data)&0xffffffff)
png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',32,32,8,6,0,0,0))+chunk(b'IDAT',zlib.compress((b'\x00'+b'\x30\x90\xe0\xff'*32)*32))+chunk(b'IEND',b'')
index=E_B_L_C_.eblc_index_sub_table_1(None,f);index.indexFormat=1;index.imageFormat=17;index.names=f.getGlyphOrder();index.imageDataOffset=4
st.indexSubTables=[index]
for name in index.names:
 g=C_B_D_T_.cbdt_bitmap_format_17(None,f);g.metrics=SmallGlyphMetrics()
 for key,value in dict(height=32,width=32,BearingX=0,BearingY=26,Advance=32).items():setattr(g.metrics,key,value)
 g.imageData=png;cbdt.strikeData[0][name]=g
f['CBDT']=cbdt;f['CBLC']=cblc;f.save(root/'fixed-strike.ttf')
