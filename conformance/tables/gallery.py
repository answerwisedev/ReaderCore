"""Offline inspection of the actual page images and selected text from check.py."""

import json
from pathlib import Path
import sys


def generate(directory):
    payload = json.loads((directory / "report.json").read_bytes())
    embedded = json.dumps(payload["chapters"], ensure_ascii=False).replace("<", "\\u003c")
    (directory / "index.html").write_text(HTML.replace("/*CHAPTERS*/", embedded), encoding="utf-8")


HTML = """<!doctype html>
<html lang="zh-Hans"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src 'self' file: data:; style-src 'unsafe-inline'; script-src 'unsafe-inline'">
<link rel="icon" href="data:,">
<title>ReaderCore · 跨页表格</title>
<style>
:root{--ink:#173e3b;--teal:#195d57;--cream:#f6f5ee;--line:#ccd8d1;--red:#904129}
*{box-sizing:border-box}body{margin:0;font:15px/1.6 system-ui,"PingFang SC",sans-serif;background:var(--cream);color:var(--ink)}
.wrap{margin:auto;width:min(1450px,94%)}header{background:#193f3d;color:#fff;padding:24px 0}
header small{font:600 16px Georgia,serif;color:#f6d6a3}h1{font:600 31px/1.3 "Songti SC",Georgia,serif;margin:4px 0}
.row,nav{display:flex;align-items:center;gap:12px;flex-wrap:wrap}.row{justify-content:space-between}
button,select,a{background:transparent;color:inherit;font:inherit;cursor:pointer;text-decoration:none}
button,select,a[download]{padding:6px 12px;border-radius:8px;border:1px solid var(--line);background:white}
a[download]{background:none;border-color:#8ea8a0}
button[aria-pressed=true]{color:white;background:var(--teal);border-color:var(--teal)}
button:focus-visible,select:focus-visible,a:focus-visible,summary:focus-visible{outline:3px solid #cf8c55;outline-offset:3px}
.controls{padding-top:18px}nav{gap:6px}.intro{margin:12px 0 8px;color:#496561}
.stats{display:flex;gap:12px;flex-wrap:wrap;align-items:baseline;padding:10px 0 12px;border-top:1px solid var(--line)}
.stats strong{font-weight:600}.stats a{border-bottom:1px solid #8cae9e}.stats label{margin-left:auto;font-weight:600;color:var(--red);cursor:pointer}
input[type=checkbox]{accent-color:var(--teal)}summary{cursor:pointer;color:var(--teal)}
pre{margin:8px auto 14px;white-space:pre-wrap;overflow-wrap:anywhere;background:white;padding:18px;border-radius:10px;font:16px/1.55 Georgia,serif}
#pages{display:flex;align-items:flex-start;justify-content:center;gap:24px;flex-wrap:wrap;margin:20px 0}
figure{background:white;box-shadow:0 5px 18px #183c3212;border-radius:8px;overflow:hidden;max-width:100%;margin:0;scroll-margin-top:16px}
figcaption{padding:10px 14px;font-size:14px;color:var(--red);border-bottom:1px solid var(--line)}
img{display:block;max-width:100%;height:auto}figure a{cursor:zoom-in}
footer{border-top:1px solid var(--line);padding:15px 0 28px;color:#506b67;font-size:14px}
footer a,#crosslinks a{border-bottom:1px solid #8cae9e}
@media(max-width:650px){body{font-size:14px}header{padding:14px 0}h1{font-size:22px}header small{font-size:14px}
button,select,a[download]{padding:6px 8px}.stats{gap:9px}.stats label{margin-left:0}.controls{padding-top:12px}
#sizes{width:100%;order:1}#sizes button{flex:1;padding-inline:3px}}
</style></head>
<body>
<header><div class="wrap row"><div><small>ReaderCore &nbsp; / &nbsp; FLOW</small>
<h1>跨页表格 · 北岸潮位簿</h1></div><a href="books/north-bank-ledger.epub" download>下载 EPUB</a></div></header>
<main class="wrap">
<div class="row controls">
<nav id="chapters" aria-label="选择样章"></nav>
<nav id="sizes" aria-label="视口尺寸"></nav>
<select id="mode" aria-label="断行策略"><option value="optimized">段落优化</option><option value="greedy">逐行断行</option></select>
</div>
<p class="intro" id="intro"></p>
<div class="stats"><strong id="summary"></strong>
<a id="continuation">查看重复表头</a><a id="longRow">查看跨页长行</a>
<label><input id="highlight" type="checkbox"> 显示整表选区</label></div>
<details><summary id="textLabel"></summary>
<p>原始文本按文档顺序保留单元格之间的空白，邻接单元格可能没有分隔符。续页表头只参与显示。</p>
<pre id="copied" lang="en"></pre></details>
<details id="rowspan"><summary>另看 480 × 448 下跨页的合并单元格</summary>
<p>05:30 有两笔读数。翻页后，第二笔读数上方应有表头，左侧的时间列应留空。</p>
<nav id="crosslinks"><a id="outer" target="_blank" rel="noopener">外侧读数 · 上页</a>
<a id="inner" target="_blank" rel="noopener">内侧读数 · 下页</a></nav></details>
<section id="pages" aria-label="渲染书页"></section>
<footer class="row"><span>点击书页可打开原图。切换宽度后，原文选区应保持一致。</span>
<nav><a id="preview" target="_blank" rel="noopener">首屏预览</a><a href="report.json" target="_blank" rel="noopener">验收报告</a><a href="#top">返回页首</a></nav></footer>
</main>
<script>
const chapters=/*CHAPTERS*/;
const names={watch:'雾中的钟声',table:'每日记录'};
const get=id=>document.getElementById(id);
const widths=Object.keys(Object.values(chapters)[0].layouts);
let current=Object.keys(chapters)[0],size=widths[0];
function button(id,key,label,fn){
 const b=document.createElement('button'); b.textContent=label; b.value=key;
 b.onclick=()=>{fn(key);render()};get(id).appendChild(b);
}
for(const key of Object.keys(chapters))button('chapters',key,names[key],key=>current=key);
for(const w of widths)button('sizes',w,w.replace('x',' × '),key=>size=key);
function render(){
 const chapter=chapters[current],mode=get('mode').value,s=chapter.layouts[size][mode];
 const dir=[current,size,mode].join('/')+'/';
 document.querySelectorAll('button').forEach(b=>b.setAttribute('aria-pressed',b.value===current||b.value===size));
 get('intro').textContent=current==='watch'?'检查合并单元格、跨页长记录和表格前后的正文。开启选区后，续页表头应保持未选中。':'18 条每日记录按顺序排列。续页重复表头，短行整体换页。';
 get('summary').textContent=s.pages+' 页 · '+s.headerPages.length+' 次重复表头 · '+s.pageResumes+' 次断点恢复';
 get('continuation').href='#page-'+s.headerPages[0];
 get('longRow').hidden=!s.longRowPages.length;
 get('longRow').textContent=s.longRowPages.length>1?'查看跨页长行':'查看长行';
 get('longRow').href='#page-'+s.longRowPages[0];
 get('textLabel').textContent='核对复制结果 · '+s.copyBytes.toLocaleString('zh-CN')+' 个 UTF-8 字节';
 get('copied').textContent=chapter.selection.text;get('preview').href=dir+'preview.png';
 get('rowspan').hidden=!chapter.rowspanProbe;
 if(chapter.rowspanProbe){
  const rowPages=chapter.rowspanProbe[mode].rowPages;
  ['outer','inner'].forEach((id,i)=>get(id).href='rowspan/'+mode+'/page-'+rowPages[i]+'.png');
 }
 const list=get('pages');list.replaceChildren();
 for(let n=1;n<=s.pages;n++){
  const figure=document.createElement('figure');figure.id='page-'+n;
  const label=document.createElement('figcaption');
  const status=s.headerPages.includes(n)?'重复表头':s.tablePages.includes(n)?'原始表头':'正文';
  label.textContent='第 '+n+' 页 · '+status+(s.longRowPages.includes(n)?(s.longRowPages.length>1?' · 跨页长行':' · 长行') : '');
  const src=dir+(get('highlight').checked?'copy-':'page-')+n+'.png';
  const a=document.createElement('a');a.target='_blank';a.rel='noopener';a.href=src;
  const img=new Image();img.alt=names[current]+'第 '+n+' 页';img.src=src;
  a.append(img);figure.append(label,a);list.append(figure);
 }
}
get('mode').onchange=render;get('highlight').onchange=render;render();
</script>
</body></html>"""


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: gallery.py CHECK_OUTPUT")
    generate(Path(sys.argv[1]))
