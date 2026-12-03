"""Independent reusable SVG/PNG scene renderer. MIT; bundled OFL letter outlines; no font binaries or vendor artwork."""
import math,struct,zlib,json
from pathlib import Path
from xml.sax.saxutils import escape
FONT=json.loads((Path(__file__).resolve().parent/'letter-contours.json').read_text())['glyphs']

# Independently specified monoline lettering, coordinates on a 4x6 design grid.
LETTERS={
 'A':[(0,6,2,0,4,6),(1,4,3,4)],'B':[(0,0,0,6,3,6,4,5,4,4,3,3,0,3),(0,0,3,0,4,1,4,2,3,3)],
 'C':[(4,0,1,0,0,1,0,5,1,6,4,6)],'D':[(0,0,0,6,2,6,4,4,4,2,2,0,0,0)],
 'E':[(4,0,0,0,0,6,4,6),(0,3,3,3)],'F':[(4,0,0,0,0,6),(0,3,3,3)],
 'G':[(4,1,3,0,1,0,0,1,0,5,1,6,4,6,4,3,2,3)],'H':[(0,0,0,6),(4,0,4,6),(0,3,4,3)],
 'I':[(0,0,4,0),(2,0,2,6),(0,6,4,6)],'J':[(0,0,4,0,4,5,3,6,1,6,0,5)],
 'K':[(0,0,0,6),(4,0,0,3,4,6)],'L':[(0,0,0,6,4,6)],'M':[(0,6,0,0,2,3,4,0,4,6)],
 'N':[(0,6,0,0,4,6,4,0)],'O':[(1,0,3,0,4,1,4,5,3,6,1,6,0,5,0,1,1,0)],
 'P':[(0,6,0,0,3,0,4,1,4,2,3,3,0,3)],'Q':[(1,0,3,0,4,1,4,5,3,6,1,6,0,5,0,1,1,0),(2,4,4,6)],
 'R':[(0,6,0,0,3,0,4,1,4,2,3,3,0,3),(2,3,4,6)],'S':[(4,0,1,0,0,1,0,2,1,3,3,3,4,4,4,5,3,6,0,6)],
 'T':[(0,0,4,0),(2,0,2,6)],'U':[(0,0,0,5,1,6,3,6,4,5,4,0)],'V':[(0,0,2,6,4,0)],
 'W':[(0,0,0,6,2,3,4,6,4,0)],'X':[(0,0,4,6),(4,0,0,6)],'Y':[(0,0,2,3,4,0),(2,3,2,6)],
 'Z':[(0,0,4,0,0,6,4,6)],'+':[(0,3,4,3),(2,1,2,5)],'-':[(0,3,4,3)],'/':[(0,6,4,0)],
 '0':[(1,0,3,0,4,1,4,5,3,6,1,6,0,5,0,1,1,0)],'1':[(1,1,2,0,2,6),(0,6,4,6)],
 '2':[(0,1,1,0,3,0,4,1,4,2,0,6,4,6)],'3':[(0,0,4,0,2,3,4,4,4,5,3,6,0,6)],
 '4':[(3,6,3,0,0,4,4,4)],'5':[(4,0,0,0,0,3,3,3,4,4,4,5,3,6,0,6)],
 '6':[(4,0,1,0,0,2,0,5,1,6,3,6,4,5,4,4,3,3,0,3)],'7':[(0,0,4,0,1,6)],
 '8':[(1,0,3,0,4,1,4,2,3,3,1,3,0,2,0,1,1,0),(1,3,0,4,0,5,1,6,3,6,4,5,4,4,3,3)],
 '9':[(4,3,1,3,0,2,0,1,1,0,3,0,4,1,4,5,3,6,0,6)]}

class Scene:
    def __init__(self,width=128,height=128):self.items=[];self.width=width;self.height=height
    def circle(self,x,y,r,c):self.items.append(('circle',(x,y,r),c))
    def ellipse(self,x,y,rx,ry,c):self.items.append(('ellipse',(x,y,rx,ry),c))
    def path(self,contours,c):self.items.append(('path',contours,c))
    def rect(self,x,y,w,h,c,r=0):self.items.append(('rect',(x,y,w,h,r),c))
    def line(self,points,c,width=3):self.items.append(('line',(tuple(points),width),c))
    def polygon(self,points,c):self.items.append(('polygon',tuple(points),c))
    def text(self,label,x,y,h,c='#f3f5f8',weight=.55,stretch=1):
        scale=h/6; total=(len(label)*6-2)*scale
        for i,ch in enumerate(label.upper()):
            if ch==' ':continue
            if ch in FONT:
                self.path([[(x-total*stretch/2+(i*6+a)*scale*stretch,y+b*scale) for a,b in contour] for contour in FONT[ch]],c)
            else:
                for path in LETTERS[ch]:self.line([(x-total/2+(i*6+path[j])*scale,y+path[j+1]*scale) for j in range(0,len(path),2)],c,max(.9,scale*weight))
    def svg(self,title='Generic controller glyph'):
        parts=['<svg xmlns="http://www.w3.org/2000/svg" width="%s" height="%s" viewBox="0 0 %s %s">'%(self.width,self.height,self.width,self.height),'<title>'+escape(title)+'</title>']
        for kind,v,c in self.items:
            if kind=='circle':parts.append('<circle cx="%s" cy="%s" r="%s" fill="%s"/>'%(*v,c))
            elif kind=='ellipse':parts.append('<ellipse cx="%s" cy="%s" rx="%s" ry="%s" fill="%s"/>'%(*v,c))
            elif kind=='path':parts.append('<path d="%s" fill="%s" fill-rule="evenodd"/>'%(' '.join('M '+' L '.join('%g,%g'%tuple(p) for p in contour)+' Z' for contour in v),c))
            elif kind=='rect':parts.append('<rect x="%s" y="%s" width="%s" height="%s" rx="%s" fill="%s"/>'%(*v,c))
            elif kind=='polygon':parts.append('<polygon points="%s" fill="%s"/>'%(' '.join('%g,%g'%p for p in v),c))
            else:parts.append('<polyline points="%s" fill="none" stroke="%s" stroke-width="%s" stroke-linecap="round" stroke-linejoin="round"/>'%(' '.join('%g,%g'%p for p in v[0]),c,v[1]))
        return '\n'.join(parts+['</svg>'])
    def rgba(self,w=128,h=128):
        # Software scanline supersampling. No GUI, GPU, font or imaging dependency.
        W,H=w*2,h*2; out=bytearray(W*H*4);scale=min(W/self.width,H/self.height);ox=(W-self.width*scale)/2;oy=(H-self.height*scale)/2
        def span(y,x0,x1,c):
            y=int(y);a=max(0,int(math.ceil(x0)));b=min(W,int(math.ceil(x1)))
            if 0<=y<H and b>a:out[(y*W+a)*4:(y*W+b)*4]=c*(b-a)
        def circle(x,y,r,c):
            for py in range(max(0,int(y-r)),min(H,math.ceil(y+r))):
                dy=py+.5-y
                if abs(dy)<=r:
                    dx=math.sqrt(max(0,r*r-dy*dy));span(py,x-dx,x+dx,c)
        def poly(points,c):
            contours=points if isinstance(points[0][0],(tuple,list)) else [points]
            allpoints=[p for contour in contours for p in contour]
            for y in range(max(0,int(min(p[1] for p in allpoints))),min(H,math.ceil(max(p[1] for p in allpoints)))):
                xs=[]
                for contour in contours:
                    for (x1,y1),(x2,y2) in zip(contour,contour[1:]+contour[:1]):
                        if (y1<=y+.5<y2) or (y2<=y+.5<y1):xs.append(x1+(y+.5-y1)*(x2-x1)/(y2-y1))
                xs.sort()
                for a,b in zip(xs[::2],xs[1::2]):span(y,a,b,c)
        for kind,v,color in self.items:
            c=bytes.fromhex(color.lstrip('#'))+b'\xff'
            if kind=='circle':circle(ox+v[0]*scale,oy+v[1]*scale,v[2]*scale,c)
            elif kind=='ellipse':
                cx,cy,rx,ry=v;cx=ox+cx*scale;cy=oy+cy*scale;rx*=scale;ry*=scale
                for py in range(max(0,int(cy-ry)),min(H,math.ceil(cy+ry))):
                    dy=(py+.5-cy)/ry
                    if abs(dy)<=1:
                        dx=rx*math.sqrt(max(0,1-dy*dy));span(py,cx-dx,cx+dx,c)
            elif kind=='path':poly([[(ox+x*scale,oy+y*scale) for x,y in contour] for contour in v],c)
            elif kind=='rect':
                x,y,ww,hh,r=v;x=ox+x*scale;y=oy+y*scale;ww*=scale;hh*=scale;r=min(r*scale,ww/2,hh/2)
                for py in range(max(0,int(y)),min(H,math.ceil(y+hh))):
                    dy=max(y+r-(py+.5),py+.5-(y+hh-r),0)
                    pad=r-math.sqrt(max(0,r*r-dy*dy)) if dy<=r else r
                    span(py,x+pad,x+ww-pad,c)
            elif kind=='polygon':poly([(ox+x*scale,oy+y*scale) for x,y in v],c)
            else:
                pts=[(ox+x*scale,oy+y*scale) for x,y in v[0]];r=v[1]*scale/2
                for a,b in zip(pts,pts[1:]):
                    dx,dy=b[0]-a[0],b[1]-a[1];d=math.hypot(dx,dy)
                    if d:poly([(a[0]-dy*r/d,a[1]+dx*r/d),(b[0]-dy*r/d,b[1]+dx*r/d),(b[0]+dy*r/d,b[1]-dx*r/d),(a[0]+dy*r/d,a[1]-dx*r/d)],c)
                for x,y in pts:circle(x,y,r,c)
        small=bytearray(w*h*4)
        for y in range(h):
            for x in range(w):
                indexes=[((y*2+dy)*W+x*2+dx)*4 for dy in (0,1) for dx in (0,1)];alpha=sum(out[i+3] for i in indexes)
                if alpha:
                    j=(y*w+x)*4
                    small[j:j+4]=bytes([sum(out[i+k]*out[i+3] for i in indexes)//alpha for k in range(3)]+[alpha//4])
        return bytes(small)

def png(path,w,h,rgba):
    if len(rgba)!=w*h*4:raise ValueError('RGBA length')
    def chunk(tag,b):return struct.pack('>I',len(b))+tag+b+struct.pack('>I',zlib.crc32(tag+b)&0xffffffff)
    data=b''.join(b'\0'+rgba[y*w*4:(y+1)*w*4] for y in range(h))
    path.write_bytes(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>2I5B',w,h,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(data,9))+chunk(b'IEND',b''))
