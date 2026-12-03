# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
# SPDX-License-Identifier: GPL-2.0-or-later
"""Private derived touchpad prompts. No writes to the player's game dump.

Texture identification and BC3 layout adapted from Liondarkz/issn_pc
scripts/infamous_prompts.py (GPL-2.0-or-later). Rendering/binding integration
is specific to this launcher's runtime controls.
"""
import hashlib,json,mmap,os,shutil,struct,threading
from pathlib import Path
from PySide6.QtCore import Qt,QRectF,QPointF
from PySide6.QtGui import QImage,QPainter,QColor,QFont,QFontDatabase,QPolygonF,QGuiApplication,QPen
from bc3_encoder import encode_bc3

from prompt_style import STYLE_VERSION, FIRST_LIGHT_THEME, neon_keycap, neon_arrow, neon_ink, keycap, gesture, mouse, vivid, arrow, PAPER, BLACK, ARROWS, text

VERSION=STYLE_VERSION
_progress=threading.local()
def set_progress_callback(callback):_progress.callback=callback
def report_progress(phase,done,total):
 callback=getattr(_progress,'callback',None)
 if callback:callback(phase,done,total)
AREA_PACKAGES=('a8.hires.xpps', 'b1.hires.xpps', 'b17.hires.xpps', 'b18.hires.xpps', 'b22.hires.xpps', 'b41.hires.xpps', 'b45.hires.xpps', 'b48.hires.xpps', 'b51.hires.xpps', 'b53.hires.xpps', 'b63.hires.xpps', 'b67.hires.xpps', 'b68.hires.xpps', 'b7.hires.xpps', 'b8.hires.xpps', 'b90.hires.xpps', 'c15.hires.xpps', 'c2.hires.xpps', 'c21.hires.xpps', 'c30.hires.xpps', 'c34.hires.xpps', 'c35.hires.xpps', 'c38.hires.xpps', 'c42.hires.xpps', 'c44.hires.xpps', 'c46.hires.xpps', 'c6.hires.xpps', 'c61.hires.xpps', 'c68.hires.xpps', 'c89.hires.xpps')
PACKAGES=('core_common.sprig.xpps','core_seaport.sprig.xpps','msn_smi.sprig.xpps','msn_vor.sprig.xpps')
HASHES={bytes.fromhex('26566e881b66276a'):('hold',512,512,10),bytes.fromhex('59666b0a8697b628'):('swipe',512,512,10),
 bytes.fromhex('0e56e2aa9a59c237'):('triangle',128,128,8),bytes.fromhex('a54687fd3c3f0041'):('square',128,128,8),
 bytes.fromhex('8d2f945eed7bd661'):('dpad',256,256,9),bytes.fromhex('749cd5aff5fcfe6a'):('dpad',256,256,9),
 bytes.fromhex('c49ce6e8ab97b628'):('spray',128,256,9),bytes.fromhex('7a324f4b1343fcba'):('spray',128,256,9),bytes.fromhex('f837ecc1a2681118'):('spray',128,256,9)}
# Area hires packs contain their own trigger stencils, independently of core_seaport.
HASHES.update({bytes.fromhex('e4d0c6bf37bebc00'):('spray',128,256,9),
 bytes.fromhex('6660121129bebc00'):('spray_left',128,256,9)})

def layout(w,h,levels=10):
 out=[];offset=0
 for level in range(levels):
  bw,bh=max(((w>>level)+3)//4,1),max(((h>>level)+3)//4,1)
  pitch,rows=(bw+7)&~7,(bh+7)&~7
  while pitch*rows*16%256:pitch+=8
  out.append((offset,bw,bh,pitch));offset+=pitch*rows*16
 return out,offset

def block_offset(x,y,pitch):
 morton=sum(((x>>b)&1)<<(2*b)|((y>>b)&1)<<(2*b+1) for b in range(3))
 return (((y//8)*(pitch//8)+x//8)*64+morton)*16

def find(data):
 if len(data)<0x98 or data[:4]!=b'KCAP':return []
 doff,dsize=struct.unpack_from('<II',data,0x28)
 if doff+dsize>len(data):return []
 jobs=[]
 for digest,(kind,expected_w,expected_h,expected_levels) in HASHES.items():
  pos=data.find(digest)
  while pos>=0:
   item=pos-0x48
   if doff<=item and item+0x60<=len(data):
    base,w1,w2,w3=struct.unpack_from('<4I',data,item+0x28)
    w,h=(w2&16383)+1,((w2>>14)&16383)+1
    levels=((w3>>16)&15)+1
    if ((w1>>20)&63,(w3>>20)&31,w3>>28,levels,w,h)==(37,13,9,expected_levels,expected_w,expected_h) and base+layout(w,h,levels)[1]<=dsize:
     jobs.append((doff+base,w,h,levels,kind));break
   pos=data.find(digest,pos+1)
 return jobs

def decode(data,start,w,h):
 pitch=layout(w,h,1)[0][0][3];out=bytearray(w*h*4)
 def rgb(v):return (((v>>11)&31)*255//31,((v>>5)&63)*255//63,(v&31)*255//31)
 for by in range(h//4):
  for bx in range(w//4):
   at=start+block_offset(bx,by,pitch);a0,a1=data[at],data[at+1];bits=int.from_bytes(data[at+2:at+8],'little')
   alpha=[a0,a1]+([(a0*(7-i)+a1*i)//7 for i in range(1,7)] if a0>a1 else [(a0*(5-i)+a1*i)//5 for i in range(1,5)]+[0,255])
   c0,c1,indices=struct.unpack_from('<HHI',data,at+8);p0,p1=rgb(c0),rgb(c1)
   colors=[p0,p1,tuple((2*x+y)//3 for x,y in zip(p0,p1)),tuple((x+2*y)//3 for x,y in zip(p0,p1))]
   for i in range(16):
    x,y=bx*4+i%4,h-1-(by*4+i//4);dest=(y*w+x)*4
    out[dest:dest+4]=bytes((*colors[(indices>>(2*i))&3],alpha[(bits>>(3*i))&7]))
 return QImage(bytes(out),w,h,QImage.Format_RGBA8888).copy()

def render(original,label,kind,style='keyboard'):
 """Shared painted keys, confined to the verified gesture overlay."""
 out=original.copy();p=QPainter(out);p.setRenderHint(QPainter.Antialiasing)
 box=QRectF(12,50,230,96)
 p.setPen(Qt.NoPen);p.setBrush(QColor(8,10,14,248))
 p.drawRoundedRect(box.adjusted(-6,-6,6,6),16,16)
 gesture(p,box,label,kind,style)
 p.end();return out


def render_disc(original,label):
 """Preserve the original outer karma ring and splatter, with vivid dynamic labels."""
 out=original.copy();s=out.width();c=s/2
 pixels=[original.pixelColor(x,y) for y in range(int(c-s*.2),int(c+s*.2)) for x in range(int(c-s*.2),int(c+s*.2))]
 ink=vivid(max(pixels,key=lambda z:max(z.red(),z.green(),z.blue())-min(z.red(),z.green(),z.blue())))
 p=QPainter(out);p.setRenderHint(QPainter.Antialiasing)
 p.setPen(Qt.NoPen);p.setBrush(BLACK);p.drawEllipse(QPointF(c,c),s*.30,s*.30)
 keycap(p,QRectF(c-s*.23,c-s*.23,s*.46,s*.46),label,ink)
 p.end();return out


def draw_key(p,box,label,ink=None):
 # Compatibility entry point: all new binding caps use the shared renderer.
 keycap(p,box,label,ink)


def render_dpad(original,labels):
 out=original.copy();s=out.width();c=s/2
 p=QPainter(out);p.setRenderHint(QPainter.Antialiasing)
 p.setPen(Qt.NoPen);p.setBrush(BLACK);p.drawEllipse(QPointF(c,c),s*.29,s*.29)
 for key,dx,dy in (('up',0,-1),('down',0,1),('left',-1,0),('right',1,0)):
  samples=[original.pixelColor(round(c+dx*s*.14)+ix,round(c+dy*s*.14)+iy) for ix in range(-5,6) for iy in range(-5,6)]
  color=vivid(max(samples,key=lambda q:q.red()+q.green()+q.blue()))
  x,y=c+dx*s*.17,c+dy*s*.17
  box=QRectF(x-s*.085,y-s*.085,s*.17,s*.17)
  if labels[key] in ARROWS:arrow(p,box,labels[key],color)
  else:keycap(p,box,labels[key],color)
 p.end();return out


def render_spray(original,label):
 out=original.copy();w,h=out.width(),out.height()
 # Sample pigment, excluding the light controller glyph and dark empty pixels.
 samples=[]
 for y in range(int(h*.15),int(h*.78)):
  for x in range(int(w*.12),int(w*.88)):
   q=original.pixelColor(x,y)
   if q.alpha()>180 and 45<max(q.red(),q.green(),q.blue()) and not min(q.red(),q.green(),q.blue())>185:samples.append(q)
 if not samples:return out
 paint=QColor(*[sorted(getattr(q,ch)() for q in samples)[len(samples)//2] for ch in ('red','green','blue')])
 # Recolour only existing pigment; never replace the splatter with a solid rectangle.
 for y in range(int(h*.25),int(h*.75)):
  for x in range(int(w*.15),int(w*.87)):
   q=out.pixelColor(x,y)
   if q.alpha():
    color=QColor(paint);color.setAlpha(q.alpha());out.setPixelColor(x,y,color)
 p=QPainter(out);p.setRenderHint(QPainter.Antialiasing)
 if label in ('MOUSE LEFT','MOUSE RIGHT','MOUSE MIDDLE','MOUSE X1','MOUSE X2'):
  mouse(p,QRectF(w*.29,h*.29,w*.42,h*.34),label,paint)
  caption=QRectF(w*.12,h*.65,w*.76,h*.14)
  # Dark edge improves the caption on yellow/neutral paint as well as red.
  text(p,caption.translated(1,1),label,BLACK)
  text(p,caption,label,PAPER)
 else:keycap(p,QRectF(w*.23,h*.31,w*.54,h*.28),label)
 p.end();return out


def write_texture(out,start,w,h,levels,original,edited):
 """Only changed BC3 blocks and their mipmaps are replaced; all other bytes are retained."""
 count=0
 for level,(offset,bw,bh,pitch) in enumerate(layout(w,h,levels)[0]):
  size=(w>>level,h>>level)
  if min(size)<4:break
  new=edited.scaled(*size,Qt.IgnoreAspectRatio,Qt.SmoothTransformation) if level else edited
  old=original.scaled(*size,Qt.IgnoreAspectRatio,Qt.SmoothTransformation) if level else original
  new=new.convertToFormat(QImage.Format_RGBA8888);old=old.convertToFormat(QImage.Format_RGBA8888)
  npx,opx=bytes(new.constBits()),bytes(old.constBits());stride=new.bytesPerLine()
  for by in range(bh):
   for bx in range(bw):
    block=[];changed=False
    for j in range(4):
     y=size[1]-1-(by*4+j)
     for i in range(4):
      at=y*stride+(bx*4+i)*4
      block.append(tuple(npx[at:at+4]));changed|=npx[at:at+4]!=opx[at:at+4]
    if changed:
     out.seek(start+offset+block_offset(bx,by,pitch));out.write(encode_bc3(block));count+=1
 return count

def effective_label(settings,ini,environ=None,button='touchpad_left'):
 """The same precedence as runtime_pad.c: defaults, key_map, overlay key_binds."""
 env=os.environ if environ is None else environ
 label={'touchpad_left':'Tab','touchpad_right':'Backspace','triangle':'Q','square':'E','circle':'Left Shift','cross':'Space',
  'l1':'1','l2':'Mouse Right','r1':'3','r2':'Mouse Left','l3':'Z','r3':'Mouse Middle','options':'Return','up':'I','down':'K','left':'J','right':'L'}[button]
 for spec in (env.get('TLG_KEY_MAP') or env.get('ISS_KEY_MAP') or settings.get('key_map') or ini.get('key_map',''),ini.get('key_binds','')):
  for entry in str(spec).split(','):
   key,sep,value=entry.partition('=')
   if sep and key.strip().lower() in (('touchpad','touchpad_left') if button=='touchpad_left' else (button,)):
    label=value.strip().split('|')[0].strip()
 return {'backspace':'BKSP','return':'ENTER','left shift':'SHIFT','right shift':'SHIFT','left ctrl':'CTRL','right ctrl':'CTRL','none':'—'}.get(label.lower(),label.upper())

def xbox_labels():
 return dict(__style='xbox',touchpad_left='VIEW',touchpad_right='VIEW',triangle='Y',square='X',circle='B',cross='A',
             l1='LB',l2='LT',r1='RB',r2='RT',l3='LS',r3='RS',options='MENU',up='↑',down='↓',left='←',right='→')

def auto_prompt_mode(output,returncode=0):
 line=next((s.lower() for s in output.splitlines() if s.startswith('Gamepad: type=')),None)
 if line:
  return 'xbox' if ('type=xbox' in line or all(token in line for token in ('south=a ','east=b ','west=x ','north=y '))) else 'playstation'
 return 'playstation' if returncode else 'keyboard'

def game_theme(game):
 """Identify the game from param.sfo, not its folder name or the selected controller."""
 try:
  data=(Path(game)/'sce_sys/param.sfo').read_bytes()
  if data[:4]!=b'\0PSF' or len(data)<20:return 'second_son'
  keys,values,count=struct.unpack_from('<III',data,8)
  if count>4096 or 20+count*16>len(data):return 'second_son'
  fields={}
  for i in range(count):
   key,fmt,length,maximum,value=struct.unpack_from('<HHIII',data,20+i*16)
   name=data[keys+key:].split(b'\0',1)[0].decode('utf-8','replace')
   fields[name]=data[values+value:values+value+length].rstrip(b'\0').decode('utf-8','replace')
  if fields.get('TITLE_ID')=='CUSA00575' or 'first light' in fields.get('TITLE','').lower():return FIRST_LIGHT_THEME
 except (OSError,ValueError,struct.error):pass
 return 'second_son'


def profile_labels(game,label):
 labels=dict(label) if isinstance(label,dict) else {'touchpad_left':label}
 # Never trust a stale theme from another selected game.
 labels.pop('__theme',None)
 if game_theme(game)==FIRST_LIGHT_THEME:labels['__theme']=FIRST_LIGHT_THEME
 return labels


def render_neon_disc(original,label):
 # First Light's action texture is the outline glyph itself, not a painted outer ring.
 s=original.width();pixels=[original.pixelColor(x,y) for y in range(s) for x in range(s) if original.pixelColor(x,y).alpha()>80]
 color=neon_ink(max(pixels,key=lambda q:q.saturationF()*q.valueF())) if pixels else QColor('#70e9ff')
 out=QImage(original.size(),QImage.Format_RGBA8888);out.fill(Qt.transparent)
 p=QPainter(out);p.setRenderHint(QPainter.Antialiasing)
 neon_keycap(p,QRectF(s*.23,s*.23,s*.54,s*.54),label,color)
 p.end();return out


def render_neon_dpad(original,labels):
 out=original.copy();s=out.width();c=s/2
 p=QPainter(out);p.setRenderHint(QPainter.Antialiasing)
 p.setPen(Qt.NoPen);p.setBrush(QColor(0,0,0,255))
 p.drawEllipse(QPointF(c,c),s*.29,s*.29)
 for key,dx,dy in (('up',0,-1),('down',0,1),('left',-1,0),('right',1,0)):
  samples=[original.pixelColor(round(c+dx*s*.17)+ix,round(c+dy*s*.17)+iy) for ix in range(-5,6) for iy in range(-5,6)]
  color=neon_ink(max(samples,key=lambda q:q.red()+q.green()+q.blue()))
  x,y=c+dx*s*.17,c+dy*s*.17
  box=QRectF(x-s*.063,y-s*.063,s*.126,s*.126)
  if labels[key] in ARROWS:neon_arrow(p,box,labels[key],color)
  else:neon_keycap(p,box,labels[key],color)
 p.end();return out


def render_neon_gesture(original,label,kind,style):
 out=original.copy();p=QPainter(out);p.setRenderHint(QPainter.Antialiasing)
 # The luminous dot grid starts beneath this reserved gesture-label area.
 neon_keycap(p,QRectF(16,55,214,78),label,QColor('#70e9ff'))
 p.end();return out


def swipe_view_rgba(rgba):
 # Rendering-only brightness/alpha treatment for this specialized illustration.
 # The supplied PNG and all generic prompt rendering remain untouched.
 out=bytearray(rgba)
 for i in range(0,len(out),4):
  if not out[i+3]:continue
  for c in range(3):out[i+c]=min(255,round(out[i+c]*1.35))
  out[i+3]=min(255,round(out[i+3]*1.15))
 return bytes(out)


def render_latest_xbox_swipe(original):
 import approved_prompts
 rgba=swipe_view_rgba(approved_prompts.Artwork().render('xbox_view',104,104))
 glyph=QImage(rgba,104,104,QImage.Format_RGBA8888).copy()
 out=original.copy();p=QPainter(out)
 try:
  p.setRenderHint(QPainter.Antialiasing)
  # Same reserved overlay; leave source dimensions/animation/framing outside it intact.
  p.setPen(Qt.NoPen);p.setBrush(QColor(9,11,13,245))
  p.drawRoundedRect(QRectF(8,46,238,104),14,14)
  p.drawImage(14,46,glyph)
  white=QColor(255,255,255)
  p.setPen(QPen(white,3));p.setBrush(Qt.NoBrush)
  p.drawEllipse(QPointF(66,98),47,47)
  text(p,QRectF(124,72,25,44),'+',white)
  cx,cy,unit=201,98,24
  p.setPen(QPen(white,3));p.setBrush(BLACK)
  p.drawEllipse(QPointF(cx,cy),unit*.9,unit*.9)
  text(p,QRectF(cx-unit*.7,cy-unit*.7,unit*1.4,unit*1.4),'R',white)
  for direction,(dx,dy) in ARROWS.items():
   arrow(p,QRectF(cx+dx*unit*1.34-unit*.42,cy+dy*unit*1.34-unit*.42,unit*.84,unit*.84),direction,white,False)
 finally:p.end()
 return out


def render_latest_xbox_gesture(original,kind):
 if kind=='swipe':return render_latest_xbox_swipe(original)
 # Use the exact approved View glyph inside the previously verified overlay rectangle.
 import approved_prompts
 art=approved_prompts.Artwork()
 rgba=art.render('xbox_view',96,96)
 glyph=QImage(rgba,96,96,QImage.Format_RGBA8888).copy()
 out=original.copy();p=QPainter(out)
 try:
  p.drawImage(24,50,glyph)
  if kind=='swipe':
   # User correction: View + RIGHT stick.
   text(p,QRectF(124,72,26,42),'+',PAPER)
   cx,cy,unit=195,98,20
   p.setPen(QPen(PAPER,3));p.setBrush(BLACK)
   p.drawEllipse(QPointF(cx,cy),unit*.78,unit*.78)
   text(p,QRectF(cx-unit*.7,cy-unit*.7,unit*1.4,unit*1.4),'R',PAPER)
   for direction,(dx,dy) in ARROWS.items():
    arrow(p,QRectF(cx+dx*unit*1.34-unit*.42,cy+dy*unit*1.34-unit*.42,unit*.84,unit*.84),direction,PAPER,False)
 finally:p.end()
 return out


def render_prompt(original,kind,labels):
 # Intentional original PlayStation D-pad exception, ahead of every theme/fallback.
 if kind=='dpad' and labels.get('__style')=='xbox':return original.copy()
 if kind in ('hold','swipe') and labels.get('__style')=='xbox' and labels.get('__latest_approved') and labels.get('__theme')!=FIRST_LIGHT_THEME:
  return render_latest_xbox_gesture(original,kind)
 if labels.get('__theme')==FIRST_LIGHT_THEME:
  if kind in ('triangle','square'):return render_neon_disc(original,labels[kind])
  if kind=='dpad':return render_neon_dpad(original,labels)
  if kind=='hold':return render_neon_gesture(original,labels['touchpad_left'],kind,labels.get('__style','keyboard'))
  # Unknown First Light families need their own verified neon layout, never paint them.
  raise ValueError('First Light prompt family has no verified neon layout: '+kind)
 if kind in ('triangle','square'):return render_disc(original,labels[kind])
 if kind=='dpad':return render_dpad(original,labels)
 if kind in ('spray','spray_left'):return render_spray(original,labels['l2' if kind=='spray_left' else 'r2'])
 return render(original,'VIEW' if labels.get('__style')=='xbox' else 'TAB' if kind=='swipe' else labels['touchpad_left'],kind,labels.get('__style','keyboard'))


def patch(source,dest,label):
 with Path(source).open('rb') as handle,mmap.mmap(handle.fileno(),0,access=mmap.ACCESS_READ) as data:
  jobs=find(data)
  # Skip the entire D-pad texture/mip chain; even decode/re-encode would alter source bytes.
  if isinstance(label,dict) and label.get('__style')=='xbox':jobs=[job for job in jobs if job[-1]!='dpad']
  if not jobs:return 0
  # A package is published only after all edits succeeded. Never reuse a partial copy.
  partial=Path(str(dest)+'.part')
  try:
   shutil.copyfile(source,partial)
   with partial.open('r+b') as out:
    for start,w,h,levels,kind in jobs:
     original=decode(data,start,w,h)
     # Swiping is hard-wired to Tab + arrows in this runtime, independently of click bindings.
     labels={k:effective_label({}, {},{},button=k) for k in ('touchpad_left','triangle','square','circle','cross','l2','r2','up','down','left','right')}
     labels.update(profile_labels(Path(source).parents[2],label))
     edited=render_prompt(original,kind,labels)
     write_texture(out,start,w,h,levels,original,edited)
   os.replace(partial,dest)
  finally:
   partial.unlink(missing_ok=True)
 return len(jobs)

def build(game,user,label):
 label=profile_labels(game,label)
 target=Path(user)/'touchpad-prompts';target.mkdir(parents=True,exist_ok=True)
 mounts=[];matched=0
 # Scan only the verified stencil-bearing areas, rather than every world package.
 # Missing area names are harmless for the other game. Existing cache keys remain valid.
 names=[name for name in (*PACKAGES,*AREA_PACKAGES) if (Path(game)/'art/cache'/name).is_file()]
 total=sum((Path(game)/'art/cache'/name).stat().st_size for name in names);done=0
 report_progress('prompts',0,total)
 for name in names:
  source=Path(game)/'art/cache'/name
  if not source.is_file():continue
  stat=source.stat();key=hashlib.sha256(f'{VERSION}|{source.resolve()}|{stat.st_size}|{stat.st_mtime_ns}|{label}'.encode()).hexdigest()[:24]
  dest=target/(key+'-'+name);stamp=dest.with_suffix('.json')
  try:meta=json.loads(stamp.read_text())
  except (ValueError,OSError):meta={}
  if meta.get('source_key')==key and meta.get('count')==0:
   done+=stat.st_size;report_progress('prompts',done,total);continue
  if meta.get('source_key')!=key or not dest.is_file() or dest.stat().st_size!=stat.st_size:
   n=patch(source,dest,label)
   stamp.write_text(json.dumps({'source_key':key,'count':n,'private_derived_game_data':True}),encoding='utf-8')
   if not n:
    done+=stat.st_size;report_progress('prompts',done,total);continue
  matched+=1
  if len(os.fsencode(dest.resolve()))>=512:raise ValueError('prompt cache path exceeds runtime mount limit')
  # World packages use the game's /hostapp/art loader. The language atlas uses
  # a separate /app0 route. Mounting world replacements only at /app0 leaves R2 unchanged.
  # Both absolute and relative package loads must resolve to the same private copy.
  for route in ('/hostapp','/app0'):mounts.extend(['--mount',f'{route}/art/cache/{name}={dest.resolve()}'])
  done+=stat.st_size;report_progress('prompts',done,total)
 if not matched:print('Touchpad prompts: no verified textures found; original prompts retained.',flush=True)
 return mounts

def cache_keys(game,label):
 """The keys build() gives this label set's packs (same formula as build)."""
 label=profile_labels(game,label)
 keys=set()
 for name in (*PACKAGES,*AREA_PACKAGES):
  source=Path(game)/'art/cache'/name
  if source.is_file():
   stat=source.stat();keys.add(hashlib.sha256(f'{VERSION}|{source.resolve()}|{stat.st_size}|{stat.st_mtime_ns}|{label}'.encode()).hexdigest()[:24])
 return keys

def prune(user,keep):
 """Delete prompt packs no current style uses (2026-11-26): every new VERSION or key-bind change
 wrote a new full set (core_common alone 303 MB) and the old ones were never removed (one PC: 5 GB).
 Only this module's packs and their stamps; the language atlas (prompt_font) is left alone."""
 target=Path(user)/'touchpad-prompts';ours=(*PACKAGES,*AREA_PACKAGES);removed=0
 if not target.is_dir():return 0
 for path in target.iterdir():
  key,sep,rest=path.name.partition('-')
  if not sep or len(key)!=24 or any(c not in '0123456789abcdef' for c in key) or key in keep:continue
  base=rest[:-5] if rest.endswith('.part') else rest
  if base not in ours and base[:-5]+'.xpps' not in ours:continue   # name.xpps, name.json, name.xpps.part
  try:
   if path.is_file():size=path.stat().st_size;path.unlink();removed+=size
  except OSError:pass
 if removed:print(f'Touchpad prompts: removed {removed>>20} MB of outdated prompt packs.',flush=True)
 return removed

def prepare_launch(settings,user,probe,probe_env,no_window=0,*,ini_lines=None,resolved_language=None,discovery=None):
 import subprocess
 pad_report=None
 mode=settings.get('touchpad_prompt_style','auto')
 if mode not in ('auto','keyboard','xbox'):return []
 if QGuiApplication.instance() is None:
  print('Touchpad prompts: command-line launch without Qt; original prompts retained.',flush=True);return []
 if mode=='auto':
  try:
   result=subprocess.run([str(probe),'--gamepad'],capture_output=True,text=True,timeout=10,env=probe_env,creationflags=no_window)
   pad_report=result.stdout
   if discovery is not None and result.returncode==0:discovery['pad_report']=pad_report
   mode=auto_prompt_mode(result.stdout,result.returncode)
   if mode=='playstation':return []
  except (OSError,subprocess.SubprocessError):return []
 ini={}
 try:
  lines=(Path(user)/'tlg.ini').read_text(encoding='utf-8').splitlines() if ini_lines is None else ini_lines
  for line in lines:
   key,sep,value=line.partition('=')
   if sep and not line.lstrip().startswith(('#',';')):ini[key.strip()]=value.strip()
 except OSError:pass
 try:
  import graffiti_bindings
  if pad_report is None:
   result=subprocess.run([str(probe),'--gamepad'],capture_output=True,text=True,timeout=10,env=probe_env,creationflags=no_window)
   pad_report=result.stdout
   if discovery is not None and result.returncode==0:discovery['pad_report']=pad_report
  motion_bindings=graffiti_bindings.from_probe(pad_report,probe_env)
  keyboard={key:effective_label(settings,ini,button=key) for key in ('touchpad_left','touchpad_right','triangle','square','circle','cross','l1','l2','r1','r2','l3','r3','options','up','down','left','right')}
  xbox=xbox_labels()
  for group in (keyboard,xbox):
   group['__graffiti_bindings']=motion_bindings
   group['__graffiti_cues_version']=1
  import approved_prompts
  if approved_prompts.active(user):xbox['__latest_approved']='latest-redesign-20261130-v2'
  labels=xbox if mode=='xbox' else keyboard
  mounts=build(settings['game_dir'],user,labels)
  # Keep the current keyboard AND Xbox sets (switching style does not rebuild); drop the rest.
  try:prune(user,cache_keys(settings['game_dir'],xbox)|cache_keys(settings['game_dir'],keyboard))
  except OSError:pass
  report_progress('finishing',0,0)
  from infamous_run import resolve_game_language
  import prompt_font
  lang=resolve_game_language(settings) if resolved_language is None else resolved_language
  language={'en':'english','en_GB':'british','pt_BR':'brazilian','pt_PT':'portuguese','es_LA':'latino','es':'spanish','fr':'french','fr_CA':'french','de':'german','it':'italian','ja':'japanese','ru':'russian','pl':'polish','nl':'dutch','tr':'turkish','fi':'finnish','sv':'swedish','da':'danish','no':'norwegian'}.get(lang,'english')
  if not (Path(settings['game_dir'])/'art/cache'/f'lang_{language}_text.xpps').is_file():language='english'
  import approved_prompts
  generic_labels=approved_prompts.resolve_labels(settings,ini,labels,mode) if approved_prompts.active(user) else labels
  mounts+=prompt_font.build(settings['game_dir'],user,language,generic_labels)
  assert mounts.count('--mount')<=254
  if mounts:print(f'Touchpad prompts: {mode} icons enabled (takes effect for this session).',flush=True)
  return mounts
 except (OSError,ValueError,struct.error,AssertionError,subprocess.SubprocessError) as error:
  print(f'Touchpad prompts: using original prompts ({error})',flush=True);return []
# END FROZEN BASE SOURCE
