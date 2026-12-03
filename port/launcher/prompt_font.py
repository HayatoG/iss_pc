# Full readable module. See verification/compile_sources.py for exact frozen topology.

# BEGIN FROZEN BASE SOURCE

# SPDX-License-Identifier: GPL-2.0-or-later

# Icon-font identification adapted from Liondarkz/issn_pc scripts/infamous_glyphs.py.

import struct,hashlib,json,os,sys

from pathlib import Path

from PySide6.QtCore import Qt,QRectF,QPointF

from PySide6.QtGui import QImage,QPainter,QColor,QFont,QFontDatabase,QPolygonF



ICONS={0xF080:'circle',0xF081:'square',0xF082:'triangle',0xF083:'cross',

 0xF084:'l1',0xF085:'l2',0xF086:'r1',0xF087:'r2',0xF088:'options',0xF089:'options',

 0xF08B:'l3',0xF08D:'r3',0xF08E:'cross',0xF08F:'circle',0xF091:'right',0xF092:'up',0xF093:'left',0xF094:'down',0xF098:'touchpad_left',

 0xF0E0:'l1',0xF0E1:'l2',0xF0E2:'r1',0xF0E3:'r2',0xF0E4:'l3',0xF0E5:'r3',0xF0E6:'options'}



def identify(data):

 data=bytes(data)

 if data[:4]!=b'KCAP' or len(data)<0x98:raise ValueError('not a KCAP package')

 table,=struct.unpack_from('<I',data,0x18);doff,dsize=struct.unpack_from('<II',data,0x28)

 if doff+dsize>len(data) or table+48>len(data):raise ValueError('invalid package bounds')

 _,nsec,_,nitem,_,_=struct.unpack_from('<6Q',data,table)

 if nsec>100000 or nitem>1000000 or table+48+nsec*40+nitem*12>len(data):raise ValueError('invalid item table')

 textures={}

 for i in range(nitem):

  size,off,flags=struct.unpack_from('<III',data,table+48+nsec*40+i*12)

  if size==0x60 and off+0x60<=dsize:textures[data[doff+off+0x48:doff+off+0x50]]=struct.unpack_from('<4I',data,doff+off+0x28)

 def u64(rel):return struct.unpack_from('<Q',data,doff+rel)[0]

 for slot in range(8):

  font=u64(0x40+8*slot)

  if not 0<=font<dsize-0x48:continue

  glyphs,count=u64(font+0x38),u64(font+0x40)

  if not(0<count<4096 and glyphs+count*32<=dsize):continue

  cells={}

  for i in range(count):

   code,x,y,w,h=struct.unpack_from('<5H',data,doff+glyphs+32*i);cells[code]=(x,y,w,h)

  if not any(c in cells for c in ICONS):continue

  words=textures.get(data[doff+font+0x28:doff+font+0x30])

  if words is None:continue

  base,w1,w2,w3=words;w,h=(w2&16383)+1,((w2>>14)&16383)+1

  if ((w1>>20)&63,(w3>>20)&31)!=(10,13) or w%8 or h%8 or base+w*h*4>dsize:continue

  return doff+base,w,h,cells

 raise ValueError('no supported icon font')



def swizzle(raw,w,h,inverse=False):

 out=bytearray(len(raw))

 for y in range(h):

  for x in range(w):

   index=sum(((x>>b)&1)<<(2*b)|((y>>b)&1)<<(2*b+1) for b in range(3))

   tiled=(((y//8)*(w//8)+x//8)*64+index)*4;linear=((h-1-y)*w+x)*4

   if inverse:out[tiled:tiled+4]=raw[linear:linear+4]

   else:out[linear:linear+4]=raw[tiled:tiled+4]

 return bytes(out)



def glyph(label,w,h,style='keyboard'):

 # In tiny inline menu cells, explicit names are clearer than a mouse silhouette.

 if label.startswith('MOUSE '):label={'MOUSE LEFT':'LMB','MOUSE RIGHT':'RMB','MOUSE MIDDLE':'MMB','MOUSE X1':'M4','MOUSE X2':'M5'}.get(label,label.replace('MOUSE ','M'))

 im=QImage(w*4,h*4,QImage.Format_RGBA8888);im.fill(Qt.transparent);p=QPainter(im);p.setRenderHint(QPainter.Antialiasing)

 W,H=w*4,h*4;box=QRectF(2,H*.08,W-4,H*.84)

 p.setPen(Qt.NoPen);p.setBrush(QColor('white'))

 if style=='xbox' and label in ('A','B','X','Y'):

  side=min(box.width(),box.height());box=QRectF((W-side)/2,(H-side)/2,side,side);p.drawEllipse(box)

 else:p.drawRoundedRect(box,H*.12,H*.12)

 p.setCompositionMode(QPainter.CompositionMode_Clear)

 if label.startswith('MOUSE '):

  # Clear the mouse body, leaving its outline and the pressed half filled.

  p.drawRoundedRect(box.adjusted(W*.13,H*.12,-W*.13,-H*.12),H*.10,H*.10)

  p.setCompositionMode(QPainter.CompositionMode_SourceOver);p.setBrush(QColor('white'))

  p.drawRect(QRectF(box.left()+W*.12 if label=='MOUSE LEFT' else box.center().x(),box.top()+H*.05,W*.38,H*.31))

 else:

  file=Path(getattr(sys,'_MEIPASS',Path(__file__).parent))/'qt/fonts/Barlow-SemiBold.ttf'

  if 'Barlow' not in QFontDatabase.families() and file.is_file():QFontDatabase.addApplicationFont(str(file))

  font=QFont('Barlow');font.setBold(True);px=round(H*.65)

  while px>9:

   font.setPixelSize(px);p.setFont(font)

   if p.fontMetrics().horizontalAdvance(label)<W-12:break

   px-=1

  # drawText is disabled by Qt.NoPen, even when CompositionMode_Clear is active.

  # A solid pen is required to cut readable letters out of the filled keycap.

  p.setPen(QColor('white'))

  if label in ('↑','↓','←','→'):

   dx,dy={'↑':(0,-1),'↓':(0,1),'←':(-1,0),'→':(1,0)}[label];cx,cy=box.center().x(),box.center().y();r=min(box.width(),box.height())*.30

   p.setPen(Qt.NoPen);p.setBrush(QColor('white'));p.drawPolygon(QPolygonF([QPointF(cx+dx*r,cy+dy*r),QPointF(cx-dx*r-dy*r,cy-dy*r+dx*r),QPointF(cx-dx*r+dy*r,cy-dy*r-dx*r)]))

  else:p.drawText(box,Qt.AlignCenter,label)

 p.end();return im.scaled(w,h,Qt.IgnoreAspectRatio,Qt.SmoothTransformation)



def patch(source,dest,labels):

 data=bytearray(Path(source).read_bytes());start,w,h,cells=identify(data)

 raw=swizzle(data[start:start+w*h*4],w,h);atlas=QImage(raw,w,h,QImage.Format_RGBA8888).copy();p=QPainter(atlas)

 count=0

 for code,button in ICONS.items():

  if code not in cells or button not in labels:continue

  x,y,cw,ch=cells[code]

  if not cw or not ch or x+cw>w or y+ch>h:continue

  p.setCompositionMode(QPainter.CompositionMode_Source);p.drawImage(x,y,glyph(labels[button],cw,ch,labels.get('__style','keyboard')));count+=1

 p.end();data[start:start+w*h*4]=swizzle(bytes(atlas.constBits()),w,h,True)

 import graffiti_cues
 data,_=graffiti_cues.patch(bytes(data),labels)

 partial=Path(str(dest)+'.part');partial.write_bytes(data);os.replace(partial,dest);return count



def _legacy_build(game,user,language,labels):

 # Only the active language package is mounted, keeping the native eight-mount limit.

 source=Path(game)/'art/cache'/f'lang_{language}_text.xpps'

 if not source.is_file():return []

 stat=source.stat();key=hashlib.sha256(f'font6-cues1|{source.resolve()}|{stat.st_size}|{stat.st_mtime_ns}|{sorted(labels.items())}'.encode()).hexdigest()[:24]

 target=Path(user)/'touchpad-prompts';target.mkdir(parents=True,exist_ok=True);dest=target/(key+'-'+source.name)

 if not dest.is_file():

  try:patch(source,dest,labels)

  except (ValueError,struct.error):return []

 if len(os.fsencode(dest.resolve()))>=512:return []

 return ['--mount',f'/app0/art/cache/{source.name}={dest.resolve()}']

# END FROZEN BASE SOURCE



# Approved matte/white generic assets. Existing mode selection, custom special
# texture packs, PlayStation behavior and renderer remain untouched.
def build(game,user,language,labels):
 import approved_prompts
 return approved_prompts.build(game,user,language,labels,sys.modules[__name__])
