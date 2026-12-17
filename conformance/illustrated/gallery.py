"""Generate an offline HTML index from a successful check.py --out run."""

import json
from pathlib import Path
import sys


LABELS = {
    "logbook": ("灯塔小径", "第 1 页剩余空间只放得下插图，放不下图注。图文整组移到第 2 页顶部，后文先填补第 1 页，再绕过插图和图注。"),
    "float-left": ("左浮图", "正文从右侧绕过海湾图，越过图底后回到左边界。"),
    "float-right": ("右浮图", "图片左边留出间距，后面的文字重新占满右边。"),
    "float-both": ("双侧浮图", "图片高度不同，文字先在中间流动，再依次收回两侧空间。"),
    "float-clear": ("清除浮动", "分别检查左、右和双侧浮动之后段落的起始位置。"),
    "caption": ("多行图注", "图注随图片一起占据空间，邻近文字应避开整个图框。"),
    "inline": ("行内图片", "比较图片与文字的基线、中部和文字底部三种对齐。"),
    "tidepool": ("潮间带", "留意刊头、图注、分节标题和第二幅浮图的相对位置。"),
}


def generate(directory):
    report = json.loads((directory / "report.json").read_bytes())
    cases = [(item, *LABELS[item]) for item in report["greedy"]]
    payload = json.dumps({"report": report, "cases": cases}, ensure_ascii=False).replace("<", "\\u003c")
    (directory / "index.html").write_text(TEMPLATE.replace("/*PAYLOAD*/", payload), encoding="utf-8")


TEMPLATE = """<!doctype html>
<html lang="zh-Hans">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src 'self' file: data:; style-src 'unsafe-inline'; script-src 'unsafe-inline'">
<title>ReaderCore · 图文绕排</title>
<link rel="icon" href="data:,">
<style>
*{box-sizing:border-box}body{margin:0;background:#edf0e9;color:#173a3b;font:15px/1.6 system-ui,"PingFang SC",sans-serif}
header{background:#193d3b;color:#fff;padding:24px 0}.wrap{width:min(1300px,94%);margin:auto}
.flex{display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap}
h1{font:600 30px/1.3 "Songti SC",Georgia,serif;margin:4px 0}h2{font-size:20px;margin:0}
header small{font:600 16px Georgia,serif;color:#ffdfb0}header a{border:1px solid #a4bdb5;padding:7px 16px;border-radius:8px;color:white}
button,select,a{color:inherit;cursor:pointer;text-decoration:none;font:inherit}
button,select{background:white;border:1px solid #ccd5ce;padding:6px 13px;border-radius:7px}
button[aria-pressed=true]{color:#fff;background:#286459;border-color:#286459}
button:focus-visible,select:focus-visible,a:focus-visible{outline:3px solid #c87a4b}
label{cursor:pointer}input{accent-color:#286459}.options{display:flex;align-items:center;gap:12px;flex-wrap:wrap}
#metrics{color:#773f28}#pair{padding:14px 0}#comparison{border-block:1px solid #ccd5ce;padding:10px 0}
[hidden]{display:none!important}
section{margin:20px 0}p{margin:6px 0;color:#466362}
nav{display:flex;gap:8px;flex-wrap:wrap}.paper{display:flex;align-items:flex-start;justify-content:center;gap:24px;flex-wrap:wrap}
figure{background:white;border-radius:8px;box-shadow:0 5px 24px #23433914;margin:0;max-width:100%;overflow:hidden}
figcaption{padding:10px 14px;border-bottom:1px solid #d8ded6;font-size:14px;color:#734029}
img{display:block;max-width:100%;height:auto}summary{cursor:pointer;color:#24655c}details{margin-block:14px}
#tags{display:flex;gap:8px;flex-wrap:wrap}#tags a{color:#405e59;border-bottom:1px solid #98a9a4;font-size:14px}
footer{border-top:1px solid #ccd5ce;padding:20px 0 30px;font-size:13px;color:#536864;overflow-wrap:anywhere}
@media(max-width:650px){body{font-size:14px}header{padding:14px 0}h1{font-size:22px}
button,select,header a{padding:6px 9px}section{margin:14px 0}nav,.options{gap:6px}
.options{justify-content:space-between;width:100%}figcaption{padding:8px 12px}}
</style>
</head>
<body>
<header><div class="wrap flex"><div><small>ReaderCore &nbsp; / &nbsp; FLOW</small>
<h1>图文绕排 · 灯塔小径</h1></div><a href="books/lantern-walk.epub" download>下载 EPUB 样书</a></div></header>
<main class="wrap">
<section><nav id="chapters" aria-label="样章"></nav></section>
<div class="flex"><h2 id="title"></h2><div class="options">
<select id="plan" aria-label="段落断行策略"><option value="optimized">段落优化</option><option value="greedy">逐行断行</option></select>
<label id="choice"><input type="checkbox" id="mark"> 跨页选区</label>
<label id="captionChoice"><input type="checkbox" id="caption"> 图注选区</label></div></div>
<p id="intro"></p><p id="stats"></p>
<p id="metrics"></p>
<details id="comparison"><summary>对照新旧版本的第 1 页</summary><div class="paper" id="pair"></div></details>
<details><summary>按锚点跳到对应页面</summary><p id="tags"></p></details>
<section class="paper" id="sheets" aria-label="书页"></section>
<footer>图片来自参考渲染器，点击可查看原图。本页仅展示通过自动检查的样章。<br>EPUB SHA-256 &nbsp; <span id="digest"></span></footer>
</main>
<script>
const payload=/*PAYLOAD*/;
const get=id=>document.getElementById(id);
const cases=payload.cases;
let active=0;
function sheet(src,label){
 const box=document.createElement('figure'),cap=document.createElement('figcaption');
 cap.textContent=label;
 const link=document.createElement('a');link.href=src;link.target='_blank';link.rel='noopener';
 const img=new Image();img.alt=label;img.src=src;
 link.appendChild(img);box.append(cap,link);return box;
}
function refresh(){
 const [key,name,description]=cases[active],mode=get('plan').value;
 const root=mode+'/'+key+'/';
 const data=payload.report[mode][key];
 get('digest').textContent=payload.report.bookSHA256;
 get('title').textContent=name;
 get('choice').hidden=!data.selectionPages;
 get('captionChoice').hidden=!data.selectionPages;
 get('intro').textContent=description;
 get('stats').textContent=data.pages+' 页 · '+data.images+' 处插图'+(data.selectionPages?' · 选区涉及第 '+data.selectionPages.join('、')+' 页':'');
 get('metrics').textContent=data.selectionPages?'首屏接排 '+data.leadLines+' 行 · 绕图 '+data.wrappedLines+' 行 · 图下恢复全宽 '+data.restoredLines+' 行 · 整章复制 '+data.chapterBytes.toLocaleString('zh-CN')+' 字节':'';
 const compare=get('comparison'),pair=get('pair');pair.replaceChildren();compare.hidden=!data.before;
 if(data.before){
  pair.append(sheet(root+'before.png','旧版 · 首屏接排 '+data.before.leadLines+' 行 · 全章 '+data.before.pages+' 页'),
              sheet(root+'page-1.png','新版 · 首屏接排 '+data.leadLines+' 行 · 全章 '+data.pages+' 页'));
 }
 [...get('chapters').children].forEach((b,i)=>b.setAttribute('aria-pressed',i===active));
 const tags=get('tags');tags.replaceChildren();
 Object.entries(data.anchors).forEach(([id,page])=>{
  const a=document.createElement('a');a.href='#page-'+page;a.textContent='#'+id+' · 第 '+page+' 页';tags.appendChild(a);
 });
 const pageList=get('sheets');pageList.replaceChildren();
 for(let i=1;i<=data.pages;i++){
  const hasQuote=get('mark').checked&&data.selectionPages?.includes(i);
  const hasCaption=get('caption').checked&&data.selectionPages&&i===data.anchors.caption;
  const src=root+(hasCaption?'caption':(hasQuote?'selection-':'page-')+i)+'.png';
  const count=data.imagePages.filter(p=>p===i).length;
  const label=name+' · 第 '+i+' 页'+(count?' · '+count+' 处插图':'')+
             (hasQuote?' · 跨页选区':hasCaption?' · 图注选区':'');
  const box=sheet(src,label);box.id='page-'+i;pageList.appendChild(box);
 }
}
cases.forEach((c,i)=>{
 const button=document.createElement('button');button.textContent=c[1];button.onclick=()=>{active=i;refresh()};get('chapters').appendChild(button);
});
get('mark').onchange=()=>{get('caption').checked=false;refresh()};
get('caption').onchange=()=>{get('mark').checked=false;refresh()};
get('plan').onchange=refresh;refresh();
</script>
</body>
</html>
"""


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: gallery.py CHECK_OUTPUT")
    generate(Path(sys.argv[1]))
