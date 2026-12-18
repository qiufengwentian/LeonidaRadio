"""Render the standalone typography study using the bundled actual CN font."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
from fontTools.ttLib import TTFont
from fontTools import subset
import json, hashlib

ROOT = Path(__file__).parent
FONT = ROOT.parents[2] / '.tmp/maple-demo/MapleMono-CN-Regular.ttf'
TEXT = '''LEONIDA / RADIO TYPE STUDY Maple Mono CN 原始字距 调整中文间距 同一字体 同一字号 仅改变中文间距 右侧双语歌词 底部译文 字号行高保持一致 独立视觉样稿 自写示例 不连接游戏 原始 调整 默认字距 中文字距 海风穿过空荡的街口 霓虹慢慢落在你肩头 今夜让收音机陪我远走 我们沿着海岸一直向前 The sea breeze finds an empty street. Neon settles softly on your shoulders. Let the radio take me through the night. We follow the coast into the light. 00:42 / 03:18 104.7 FM COASTLINE AFTER DARK TRACK 01 . , : / - + → 0123456789 px abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ'''

def font(size): return ImageFont.truetype(str(FONT), size)
im = Image.new('RGB', (2670, 1370), '#0b1019')
d = ImageDraw.Draw(im)
def txt(x,y,s,size=22,color='#ecf0f3',spacing=0):
    f=font(size)
    if not spacing: d.text((x,y),s,font=f,fill=color); return
    for c in s:
        d.text((x,y),c,font=f,fill=color)
        x+=d.textlength(c,font=f)+(spacing if ord(c)>127 else 0)

txt(60,36,'LEONIDA / RADIO TYPE STUDY',20,'#78c8be')
txt(60,82,'Maple Mono CN · 中文间距视觉比较',38)
txt(60,145,'同一字体 / 同一字号 / 中文 -3、-3.5、-4 px / 英文保持 0 px',21,'#9daebe')

def panel(x,gap):
    txt(x,212,f'中文间距 {gap:g} px',27)
    txt(x,256,'中文 23 / 27 px · 英文 0 px',18,'#8ca4b9')
    y=307; w=810; h=556
    # An abstract coastal night scene, drawn specifically for this demo.
    for yy in range(h):
        t=yy/h
        col=tuple(int(a+(b-a)*t) for a,b in zip((26,39,64),(12,22,34)))
        d.line((x,y+yy,x+w,y+yy),fill=col)
    d.ellipse((x+66,y+65,x+110,y+109), fill='#e5cfb0')
    d.rectangle((x,y+270,x+w,y+380),fill='#18323b')
    for xx,hh in [(0,50),(45,35),(82,70),(126,45),(167,60),(215,30)]:
        d.rectangle((x+xx,y+270-hh,x+xx+32,y+275),fill='#16212f')
    d.polygon([(x+250,y+310),(x+360,y+310),(x+650,y+h),(x,y+h)],fill='#242c38')
    d.line([(x+308,y+325),(x+326,y+365)],fill='#a38b67',width=3)
    d.line([(x+345,y+402),(x+378,y+467)],fill='#a38b67',width=4)
    d.line([(x+397,y+503),(x+428,y+556)],fill='#a38b67',width=5)
    txt(x+25,y+22,'104.7 FM',18,'#b8c9ce')
    txt(x+25,y+50,'COASTLINE AFTER DARK',13,'#7c929f')
    # Right-side lyric panel.
    d.rounded_rectangle((x+357,y+101,x+787,y+387),radius=13,fill='#101c29')
    txt(x+378,y+119,'TRACK 01 / 00:42',14,'#7a999e')
    txt(x+378,y+158,'海风穿过空荡的街口',23,'#8495a6',gap)
    txt(x+378,y+193,'The sea breeze finds',13,'#7a8899')
    txt(x+378,y+214,'an empty street.',13,'#7a8899')
    d.rectangle((x+368,y+258,x+371,y+310),fill='#7cdac4')
    txt(x+385,y+256,'霓虹慢慢落在你肩头',23,'#d9f8ed',gap)
    txt(x+385,y+293,'Neon settles softly',13,'#a7c4bf')
    txt(x+385,y+314,'on your shoulders.',13,'#a7c4bf')
    txt(x+378,y+355,'今夜让收音机陪我远走',19,'#8293a4',gap)
    text='霓虹映着海风，我们沿着安静的海岸一直向前'
    width=d.textlength(text,font=font(27))+gap*(len(text)-1)
    xx=x+(w-width)/2
    for c in text:
        d.text((xx,y+475),c,font=font(27),fill='#ffffff',stroke_width=2,stroke_fill='#000000')
        xx+=d.textlength(c,font=font(27))+gap
    txt(x,894,'右侧：23 px / 底部：27 px',19,'#9daebe')
    txt(x,932,'长句居中 / 白字黑描边 / 英文不变',20,'#7fd3bf')

panel(60,-3); panel(930,-3.5); panel(1800,-4)
d.line((60,1000,2610,1000),fill='#293440')
txt(60,1027,'原始字距与收紧字距 / 相同字号 27 px / 相同起点',23,'#78c8be')
for i,gap in enumerate([0,-3,-3.5,-4]):
    yy=1080+i*48
    txt(60,yy,f'{gap:g} px',21,'#8ca4b9')
    txt(240,yy,'霓虹映着海风，我们沿着安静的海岸一直向前',27,'#ecf0f3',gap)
txt(1500,1100,'独立视觉样稿 / 自写示例 / 不连接游戏',20,'#8e9eac')
txt(1500,1150,'Maple Mono CN · v7.9 · OFL',20,'#8e9eac')
txt(1500,1200,'HTML 默认 -4 px / 可调整至 -6 px',20,'#8e9eac')
im.save(ROOT/'preview.png')

# Verify all demo Chinese glyphs before subsetting; never silently use fallback.
tt=TTFont(FONT)
cmap=tt.getBestCmap()
TEXT += (ROOT/'index.html').read_text(encoding='utf-8') + Path(__file__).read_text(encoding='utf-8')
han=sorted({c for c in TEXT if '\u3400'<=c<='\u9fff'})
missing=[c for c in han if ord(c) not in cmap]
assert not missing, missing
evidence={'upstream':'https://github.com/subframe7536/maple-font/releases/tag/v7.9','source_asset':'MapleMono-CN-unhinted.zip','font_family':[n.toUnicode() for n in tt['name'].names if n.nameID==1][:1],'chinese_glyphs_checked':len(han),'missing_chinese_glyphs':missing,'source_sha256':hashlib.sha256(FONT.read_bytes()).hexdigest()}
opts=subset.Options(); opts.name_IDs=['*']; opts.name_legacy=True; opts.name_languages=['*']
sub=subset.Subsetter(options=opts); sub.populate(text=TEXT); sub.subset(tt)
tt.save(ROOT/'assets/MapleMono-CN-Regular.ttf')
tt.flavor='woff2'; tt.save(ROOT/'assets/MapleMono-CN-demo.woff2')
evidence['subset_note']='Demo-only subset; includes the sample glyphs, not the full Chinese character set.'
(ROOT/'font-evidence.json').write_text(json.dumps(evidence,ensure_ascii=False,indent=2),encoding='utf-8')
print(json.dumps(evidence,ensure_ascii=False,indent=2))
