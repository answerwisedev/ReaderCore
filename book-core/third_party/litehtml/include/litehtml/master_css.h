#ifndef LH_MASTER_CSS_H
#define LH_MASTER_CSS_H
#include <string>
namespace litehtml {
namespace ua_css {
inline constexpr char prefix[] = R"##(


html {
	display: block;
}

[dir="ltr"] { direction: ltr; unicode-bidi: isolate; }
[dir="rtl"] { direction: rtl; unicode-bidi: isolate; }
[dir="auto"] { bookcore-direction-auto: yes; unicode-bidi: plaintext; }
bdo { unicode-bidi: bidi-override; }
bdo[dir] { unicode-bidi: isolate-override; }
bdi { unicode-bidi: isolate; }
q::before { content: open-quote; }
q::after { content: close-quote; }

/* EPUB 3: of the namespaces a case can require, these two are drawn here.
   The first such case replaces the others and the default. */
epub\:case { display: none; }
epub\:case[required-namespace="http://www.w3.org/1998/Math/MathML"], epub\:case[required-namespace="http://www.w3.org/2000/svg"] { display: inline; }
epub\:case[required-namespace="http://www.w3.org/1998/Math/MathML"] ~ epub\:case, epub\:case[required-namespace="http://www.w3.org/2000/svg"] ~ epub\:case,
epub\:case[required-namespace="http://www.w3.org/1998/Math/MathML"] ~ epub\:default, epub\:case[required-namespace="http://www.w3.org/2000/svg"] ~ epub\:default { display: none; }

/* HTML ruby UA semantics; author styles retain normal cascade precedence. */
ruby { display: ruby; }
rt { font-size: 50%; text-indent: 0; }
rp { display: none; }

)##";
inline constexpr char suffix[] = R"##(head {
	display: none
}

meta {
	display: none
}

title {
	display: none
}

link {
	display: none
}

style {
	display: none
}

script {
	display: none
}

body {
	display:block; 
	margin:8px; 
}

p {
	display:block; 
	margin-block-start:1em; 
	margin-block-end:1em;
}

b, strong {
	display:inline; 
	font-weight:bold;
}

i, em, cite, dfn, var, address {
	display:inline; 
	font-style:italic;
}

ins, u {
	text-decoration:underline
}

del, s, strike {
	text-decoration:line-through
}

center 
{
	text-align:center;
	display:block;
}

a:link
{
	text-decoration: underline;
	color: #00f;
	cursor: pointer;
}

h1, h2, h3, h4, h5, h6, div {
	display:block;
}

h1 {
	font-weight:bold; 
	margin-block-start:0.67em; 
	margin-block-end:0.67em; 
	font-size: 2em;
}

h2 {
	font-weight:bold; 
	margin-block-start:0.83em; 
	margin-block-end:0.83em; 
	font-size: 1.5em;
}

h3 {
	font-weight:bold; 
	margin-block-start:1em; 
	margin-block-end:1em; 
	font-size:1.17em;
}

h4 {
	font-weight:bold; 
	margin-block-start:1.33em; 
	margin-block-end:1.33em
}

h5 {
	font-weight:bold; 
	margin-block-start:1.67em; 
	margin-block-end:1.67em;
	font-size:.83em;
}

h6 {
	font-weight:bold; 
	margin-block-start:2.33em; 
	margin-block-end:2.33em;
	font-size:.67em;
} 

br {
	display:inline-block;
}

br[clear="all"]
{
	clear:both;
}

br[clear="left"]
{
	clear:left;
}

br[clear="right"]
{
	clear:right;
}

span {
	display:inline
}

img {
	display: inline-block;
}

img[align="right"]
{
	float: right;
}

img[align="left"]
{
	float: left;
}

img[align=top] { vertical-align: top; }
img[align=texttop] { vertical-align: text-top; }
img[align=middle], img[align=center], img[align=absmiddle], img[align=abscenter] { vertical-align: middle; }

/* MOBI */
mbp\:pagebreak { display: block; break-before: page; }

hr {
	display: block;
	color: gray;
	margin-top: 0.5em;
	margin-bottom: 0.5em;
	margin-left: auto;
	margin-right: auto;
	border-style: inset;
	border-width: 1px
}


/***************** TABLES ********************/

/* EPUB/standards tables inherit typography. HTML quirks-mode font resets
   are deliberately not part of this continuous reader profile. */
table {
	display: table;
	box-sizing: border-box;
	border-collapse: separate;
	border-spacing: 2px;
	border-top-color:gray;
	border-left-color:gray;
	border-bottom-color:black;
	border-right-color:black;
}

col { display: table-column; }
colgroup { display: table-column-group; }

tbody {
	display:table-row-group;
	vertical-align:middle;
}

thead {
	display:table-header-group;
	vertical-align:middle;
}

tfoot {
	display:table-footer-group;
	vertical-align:middle;
}

tr {
	display: table-row;
	vertical-align: inherit;
	border-color: inherit;
}

td, th {
	display: table-cell;
	vertical-align: inherit;
	border-width:1px;
	padding:1px;
}

th {
	font-weight: bold;
}

table[border] {
	border-style:solid;
}

table[border^="0"] {
	border-style:none;
}

table[border] td, table[border] th {
	border-style:solid;
	border-top-color:black;
	border-left-color:black;
	border-bottom-color:gray;
	border-right-color:gray;
}

table[border^="0"] td, table[border^="0"] th {
	border-style:none;
}

table[rules=none], table[rules=groups], table[rules=rows], table[rules=cols], table[rules=all] {
	border-collapse: collapse;
}
table[rules=none] td, table[rules=none] th, table[rules=groups] td, table[rules=groups] th {
	border-style: none;
}
table[rules=rows] td, table[rules=rows] th { border-width: 1px; border-style: solid none; }
table[rules=cols] td, table[rules=cols] th { border-width: 1px; border-style: none solid; }
table[rules=all] td, table[rules=all] th { border-width: 1px; border-style: solid; }
table[frame] { border-width: 1px; }
table[frame=void] { border-style: hidden; }
table[frame=above] { border-style: solid hidden hidden hidden; }
table[frame=below] { border-style: hidden hidden solid hidden; }
table[frame=hsides] { border-style: solid hidden; }
table[frame=vsides] { border-style: hidden solid; }
table[frame=lhs] { border-style: hidden hidden hidden solid; }
table[frame=rhs] { border-style: hidden solid hidden hidden; }
table[frame=box], table[frame=border] { border-style: solid; }

table[align=left] {
   float: left;
}

table[align=right] {
   float: right;
}

center > table, div[align=center] > table, div[align=middle] > table, div[align=right] > table {
   margin-left: auto;
}

center > table, div[align=center] > table, div[align=middle] > table {
   margin-right: auto;
}

table[align=center] {
   margin-left: auto;
   margin-right: auto;
}

caption {
	display: table-caption;
	text-align: center;
}

caption[align=bottom] {
	caption-side: bottom;
}

td[nowrap], th[nowrap] {
	white-space:nowrap;
}

tt, code, kbd, samp {
	font-family: monospace
}

pre, xmp, plaintext, listing {
	display: block;
	font-family: monospace;
	white-space: pre;
	margin-block: 1em
}

/***************** LISTS ********************/

ul, menu, dir {
	display: block;
	list-style-type: disc;
	margin-block-start: 1em;
	margin-block-end: 1em;
	margin-inline-start: 0;
	margin-inline-end: 0;
	padding-inline-start: 40px
}

ol {
	display: block;
	list-style-type: decimal;
	margin-block-start: 1em;
	margin-block-end: 1em;
	margin-inline-start: 0;
	margin-inline-end: 0;
	padding-inline-start: 40px
}

li {
	display: list-item;
}

ul ul, ol ul {
	list-style-type: circle;
}

ol ol ul, ol ul ul, ul ol ul, ul ul ul {
	list-style-type: square;
}

dd {
	display: block;
	margin-inline-start: 40px;
}

dl {
	display: block;
	margin-block-start: 1em;
	margin-block-end: 1em;
	margin-inline-start: 0;
	margin-inline-end: 0;
}

dt {
	display: block;
}

ol ul, ul ol, ul ul, ol ol {
	margin-block-start: 0;
	margin-block-end: 0
}

blockquote {
	display: block;
	margin-block-start: 1em;
	margin-block-end: 1em;
	margin-inline-start: 40px;
	margin-inline-end: 40px;
}

/*********** FORM ELEMENTS ************/

form {
	display: block;
	margin-top: 0em;
}

option {
	display: none;
}

input, textarea, keygen, select, button, isindex {
	margin: 0em;
	color: initial;
	line-height: normal;
	text-transform: none;
	text-indent: 0;
	text-shadow: none;
	display: inline-block;
}
input[type="hidden"] {
	display: none;
}


article, aside, footer, header, hgroup, nav, section 
{
	display: block;
}

small {
	font-size: smaller;
}

big {
	font-size: larger;
}

address, details, dialog, fieldset, legend, main, search, summary {
	display: block;
}

dialog:not([open]) {
	display: none;
}

sub {
	vertical-align: sub;
	font-size: smaller;
}

sup {
	vertical-align: super;
	font-size: smaller;
}

figure {
	display: block;
	margin-block-start: 1em;
	margin-block-end: 1em;
	margin-inline-start: 40px;
	margin-inline-end: 40px;
}

figcaption {
	display: block;
}

)##";
} // namespace ua_css
inline const std::string master_css = std::string(ua_css::prefix) + ua_css::suffix;
} // namespace litehtml
#endif  // LH_MASTER_CSS_H
