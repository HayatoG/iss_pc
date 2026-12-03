# SPDX-License-Identifier: GPL-2.0-or-later
"""Approved matte/white input artwork adapter. No input or renderer changes.

Reuses prompt_font's game-specific parser, codec, fallback and tutorial edits.
ISOLATED RUNTIME QUALIFICATION CANDIDATE: approved artwork selection is ON.
Guest HUD color qualification is still FALSE; this is not a public release.
No environment variable, profile marker or player opt-in enables this build.
"""
import hashlib
import json
import math
import marshal
import sys
import types
import os
from pathlib import Path
import struct
import tempfile
import zlib

VERSION = 'approved-full-keyboard-3'
RUNTIME_COLOR_VALIDATED = False
ROOT = Path(__file__).resolve().parent / 'approved_prompt_assets'
SUPPORTED_TITLES = {'CUSA00223', 'CUSA00004', 'CUSA00575'}
SDL_NAMES=json.loads(Path(__file__).with_name('sdl_key_names.json').read_text(encoding='utf-8'))
SCANCODE_ASSETS=json.loads(Path(__file__).with_name('keyboard_scancode_assets.json').read_text(encoding='utf-8'))

# Semantic SDL names, not gameplay actions. X1 is SDL button 4 (rear/back),
# X2 button 5 (front/forward). The package names depict the opposite positions.
KEY_ASSETS = {
    **{k: 'key_' + k for k in ('e','q','f','w','a','s','d','up','down','left','right')},
    'space':'key_space', 'shift':'key_shift', 'left shift':'key_shift',
    'right shift':'key_shift', 'tab':'key_tab', 'return':'key_enter',
    'enter':'key_enter', 'ctrl':'key_ctrl', 'left ctrl':'key_ctrl',
    'right ctrl':'key_ctrl', 'escape':'key_esc', 'esc':'key_esc',
    'mouse left':'mouse_left', 'mouse right':'mouse_right',
    'mouse middle':'mouse_middle', 'mouse x1':'mouse_5', 'mouse 4':'mouse_5',
    'mouse x2':'mouse_4', 'mouse 5':'mouse_4',
    'wheel up':'mouse_scroll_up', 'wheel down':'mouse_scroll_down',
    '__wasd__':'key_wasd', '__arrows__':'key_arrows', '__mouse_move__':'mouse_move',
    '↑':'key_up', '↓':'key_down', '←':'key_left', '→':'key_right',
}
XBOX_ROLES = {
    'cross':'xbox_a', 'circle':'xbox_b', 'square':'xbox_x', 'triangle':'xbox_y',
    'l1':'xbox_lb', 'r1':'xbox_rb', 'l2':'xbox_lt', 'r2':'xbox_rt',
    'l3':'xbox_l3', 'r3':'xbox_r3', 'options':'xbox_menu',
    'up':'xbox_dpad_up', 'down':'xbox_dpad_down',
    'left':'xbox_dpad_left', 'right':'xbox_dpad_right',
}
# Stick-direction assets require an authoritative direction role. Never use a
# movement icon for L3/R3 or an arbitrary direction for a whole-stick prompt.
for _stick in ('ls','rs'):
    for _direction in ('up','down','left','right'):
        XBOX_ROLES[_stick+'_'+_direction] = 'xbox_'+_stick+'_'+_direction


def active(user):
    """Select actual approved assets for every profile in this isolated build.

    This changes selection, NOT RUNTIME_COLOR_VALIDATED or release readiness.
    The normal release guard must reject this unqualified build. Keep the
    existing explicit PlayStation path and safe composition fallback below.
    """
    return True


def select_asset(role, source, style):
    if style == 'playstation':
        return None
    if style == 'xbox':
        # Do not map generic touchpad/View/Share: left click can require LB+View.
        return XBOX_ROLES.get(role)
    if style != 'keyboard' or source is None:
        return None
    name=str(source).strip().lower()
    code=SDL_NAMES.get(name)
    if code is not None and str(code) in SCANCODE_ASSETS:
        return SCANCODE_ASSETS[str(code)]
    return KEY_ASSETS.get(name)


def resolve_labels(settings,ini,labels,mode,environ=None):
    """Retain raw SDL binding identities for generic assets only.

    Existing custom renderers still receive their original display labels. This
    mirrors the bounded runtime map grammar/precedence, never changes inputs,
    and never turns ambiguous display text (SHIFT/CTRL) into a left/right key.
    """
    if mode!='keyboard':return dict(labels)
    env=os.environ if environ is None else environ
    result=dict(labels)
    defaults=dict(cross='Space',circle='Left Shift',square='E',triangle='Q',l1='1',r1='3',
        l2='R',r2='F',l3='Z',r3='C',options='Return',touchpad_left='Tab',touchpad_right='Backspace',
        up='I',down='K',left='J',right='L',ls_up='W',ls_left='A',ls_down='S',ls_right='D',
        rs_up='Up',rs_left='Left',rs_down='Down',rs_right='Right')
    enabled=str(ini.get('mouse_enabled',settings.get('mouse_enabled',1))).lower() not in ('0','false','off')
    if enabled:defaults.update(l2='Mouse Right',r2='Mouse Left',r3='Mouse Middle')
    result.update(defaults)
    sources=set(SDL_NAMES)|{'mouse left','mouse middle','mouse right','mouse x1','mouse x2',
                           'wheel up','wheel down','wheel left','wheel right'}
    for spec in (env.get('TLG_KEY_MAP') or env.get('ISS_KEY_MAP') or settings.get('key_map') or ini.get('key_map',''),ini.get('key_binds','')):
        # Match char copy[1024] and snprintf in runtime_pad.c.
        for entry in str(spec).encode('utf-8')[:1023].decode('utf-8',errors='ignore').split(','):
            role,separator,names=entry.partition('=');role=role.strip().lower()
            if role=='touchpad':role='touchpad_left'
            if not separator or role not in defaults:continue
            if names.strip().lower()=='none':result[role]=None;continue
            valid=[name.strip() for name in names.split('|') if name.strip().lower() in sources][:8]
            if valid:result[role]=valid[0] # first valid alternative, matching existing prompt policy
    result['left_stick']='__CLUSTER_LS__'
    result['right_stick']='__MOUSE_MOVE__' if enabled else '__CLUSTER_RS__'
    result['dpad_all']='__CLUSTER_DPAD__'
    result['__style']='keyboard'
    return result


def read_png(data):
    """Bounded RGBA8 PNG decoder; CRCs/filters checked, no metadata executed."""
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('Not PNG')
    at=8; compressed=bytearray(); dimensions=None; end=False
    while at+12 <= len(data):
        size=struct.unpack_from('>I',data,at)[0]; kind=data[at+4:at+8]
        if size > 8*1024*1024 or at+12+size > len(data):
            raise ValueError('PNG chunk bounds')
        part=data[at+8:at+8+size]
        if zlib.crc32(kind+part)&0xffffffff != struct.unpack_from('>I',data,at+8+size)[0]:
            raise ValueError('PNG checksum')
        if kind==b'IHDR':
            if dimensions is not None or size!=13:raise ValueError('PNG header')
            w,h,depth,color,comp,filt,interlace=struct.unpack('>IIBBBBB',part)
            if not (0<w<=2048 and 0<h<=2048) or (depth,color,comp,filt,interlace)!=(8,6,0,0,0):
                raise ValueError('Expected bounded noninterlaced RGBA8')
            dimensions=(w,h)
        elif kind==b'IDAT':compressed.extend(part)
        elif kind==b'IEND':end=True;break
        elif kind[0]&32==0:raise ValueError('Unsupported PNG critical chunk')
        at+=12+size
    if dimensions is None or not end:raise ValueError('Incomplete PNG')
    w,h=dimensions;stride=w*4;expected=(stride+1)*h
    decoder=zlib.decompressobj();raw=decoder.decompress(compressed,expected+1)
    if len(raw)!=expected or not decoder.eof or decoder.unused_data:
        raise ValueError('PNG decompression size')
    out=bytearray(w*h*4);previous=bytearray(stride)
    for y in range(h):
        offset=y*(stride+1);mode=raw[offset];row=bytearray(raw[offset+1:offset+1+stride])
        if mode>4:raise ValueError('PNG filter')
        for i in range(stride):
            a=row[i-4] if i>=4 else 0;b=previous[i];c=previous[i-4] if i>=4 else 0
            prediction=a+b-c
            pa,pb,pc=abs(prediction-a),abs(prediction-b),abs(prediction-c)
            value=(0,a,b,(a+b)//2,a if pa<=pb and pa<=pc else b if pb<=pc else c)[mode]
            row[i]=(row[i]+value)&255
        out[y*stride:(y+1)*stride]=row;previous=row
    return w,h,bytes(out)


class Artwork:
    def __init__(self, root=ROOT):
        self.root=Path(root);self.manifests={};self.images={};self.rendered={}
        checks=json.loads((self.root/'SHA256.json').read_text(encoding='utf-8'))
        # Hash each small packaged file once at launch, not during gameplay.
        self.digest=hashlib.sha256()
        for name,expected in sorted(checks.items()):
            path=(self.root/name).resolve()
            if not path.is_relative_to(self.root.resolve()):raise ValueError('Asset path')
            data=path.read_bytes()
            if hashlib.sha256(data).hexdigest()!=expected:raise ValueError('Changed approved asset: '+name)
            self.digest.update(name.encode()+bytes.fromhex(expected))
        for family in ('keyboard_full','keyboard_mouse','xbox_matte'):
            self.manifests[family]=json.loads((self.root/family/'manifest.json').read_text(encoding='utf-8'))
        # New rebound keys share the same approved cap, not the old procedural
        # keycap design. Include their reusable lettering implementation in cache identity.
        for name in ('prompt_drawing.py','letter-contours.json','sdl_key_names.json','keyboard_scancode_assets.json'):
            self.digest.update(hashlib.sha256(Path(__file__).with_name(name).read_bytes()).digest())

    def load(self, name):
        if name not in self.images:
            family='xbox_matte' if name.startswith('xbox_') else 'keyboard_full' if name in self.manifests['keyboard_full']['icons'] else 'keyboard_mouse'
            info=self.manifests[family]['icons'][name]
            path=(self.root/family/info['file']).resolve()
            if not path.is_relative_to((self.root/family/'png').resolve()):raise ValueError('Asset path')
            w,h,rgba=read_png(path.read_bytes());x,y,cw,ch=info['content_rect_in_cell_xywh']
            if (w,h)!=(256,256) or not (0<=x<x+cw<=w and 0<=y<y+ch<=h):
                raise ValueError('Asset rectangle')
            pixels=b''.join(rgba[((y+row)*w+x)*4:((y+row)*w+x+cw)*4] for row in range(ch))
            self.images[name]=(cw,ch,pixels)
        return self.images[name]

    def render_cluster(self,sources,w,h):
        out=bytearray(w*h*4);cw=w//3;ch=h//2
        for source,(column,row) in zip(sources,((1,0),(0,1),(1,1),(2,1))):
            if source is None:continue
            name=select_asset('',source,'keyboard')
            patch=self.render(name,cw,ch) if name else self.render_key(source,cw,ch)
            if patch is None:continue
            for y in range(ch):
                i=((row*ch+y)*w+column*cw)*4;out[i:i+cw*4]=patch[y*cw*4:(y+1)*cw*4]
        return bytes(out)

    def render_key(self, source, w, h):
        """New key labels on the approved E cap's unchanged bevel and silhouette.

        Only its interior letter region is reconstructed from adjacent face
        pixels. New characters use the existing OFL outline utility, with a
        dark face and subtle light relief. Supplied artwork is never regenerated.
        """
        from prompt_drawing import Scene, FONT
        label=str(source).strip().upper()
        aliases={'LEFT ALT':'ALT','RIGHT ALT':'RALT','LEFT GUI':'WIN','RIGHT GUI':'RWIN',
                 'BACKSPACE':'BKSP','PAGEUP':'PGUP','PAGEDOWN':'PGDN','CAPSLOCK':'CAPS',
                 'PRINTSCREEN':'PRTSC','SCROLLLOCK':'SCRLK','NUMLOCKCLEAR':'NUM',
                 ';':'SCOL',',':'COMMA','.':'DOT',"'":'QUOTE','[':'LBR',']':'RBR','\\':'BSL',
                 '=':'EQUAL','`':'TILDE'}
        label=aliases.get(label,label)
        if label in ('NONE','—',''):return None
        if label.startswith(('MOUSE ','WHEEL ')) or len(label)>16 or any(c!=' ' and c not in FONT for c in label):
            raise ValueError('Approved-style artwork needed for '+str(source))
        name='generated:'+label
        if name not in self.images:
            sw,sh,cap=self.load('key_e');cap=bytearray(cap)
            # Retain every outer bevel, highlight, corner and transparent pixel.
            left,right=round(sw*.16),round(sw*.84)
            for y in range(round(sh*.19),round(sh*.82)):
                a=(y*sw+left)*4;b=(y*sw+right)*4
                for x in range(left+1,right):
                    fraction=(x-left)/(right-left);i=(y*sw+x)*4
                    for c in range(4):cap[i+c]=round(cap[a+c]*(1-fraction)+cap[b+c]*fraction)
            size=min(sh*.38,sw*.76*6/max(1,len(label)*6-2))
            scene=Scene(sw,sh);scene.text(label,sw/2+1,(sh-size)/2+1,size,'#edf0f2')
            scene.text(label,sw/2,(sh-size)/2,size,'#080d13');letters=scene.rgba(sw,sh)
            for i in range(0,len(cap),4):
                alpha=letters[i+3]
                for c in range(3):cap[i+c]=(letters[i+c]*alpha+cap[i+c]*(255-alpha))//255
            self.images[name]=(sw,sh,bytes(cap))
        return self.render(name,w,h)

    def render(self, name, w, h):
        """Contain with a transparent two-pixel gutter; premultiplied filtering.

        No palette, karma, power or HUD colors are accepted. Output is straight
        RGBA in the source encoding; the existing texture format is unchanged.
        """
        key=(name,w,h)
        if key in self.rendered:return self.rendered[key]
        sw,sh,src=self.load(name)
        if not (4<=w<=512 and 4<=h<=512):raise ValueError('Glyph extent')
        scale=min((w-4)/sw,(h-4)/sh);dw=max(1,round(sw*scale));dh=max(1,round(sh*scale))
        left=(w-dw)//2;top=(h-dh)//2;out=bytearray(w*h*4)
        # Area filtering for downsampling avoids losing thin arrows/letter strokes.
        for y in range(dh):
            y0=y*sh/dh;y1=(y+1)*sh/dh
            for x in range(dw):
                x0=x*sw/dw;x1=(x+1)*sw/dw;total=(x1-x0)*(y1-y0)
                sums=[0.,0.,0.,0.]
                for sy in range(math.floor(y0),math.ceil(y1)):
                    wy=min(y1,sy+1)-max(y0,sy)
                    for sx in range(math.floor(x0),math.ceil(x1)):
                        weight=wy*(min(x1,sx+1)-max(x0,sx));i=(sy*sw+sx)*4
                        alpha=src[i+3];sums[3]+=alpha*weight
                        for c in range(3):sums[c]+=src[i+c]*alpha*weight
                j=((y+top)*w+x+left)*4;alpha=round(sums[3]/total)
                if alpha:
                    for c in range(3):out[j+c]=min(255,round(sums[c]/sums[3]))
                    out[j+3]=alpha
        self.rendered[key]=bytes(out)
        return self.rendered[key]


def compose(data, labels, core, artwork, *, custom_codepoints=()):
    """In-memory candidate on an already custom-composed pack, never source writes.

    Caller supplies existing prompt_font module; identify/swizzle/fallback stay
    authoritative. Separate custom texture families are never opened or edited.
    """
    start,w,h,cells=core.identify(data)
    if (w,h)!=(512,512) or start<0 or start+w*h*4>len(data):raise ValueError('Atlas bounds')
    style=labels.get('__style','keyboard')
    if style not in ('keyboard','xbox','playstation'):raise ValueError('Prompt style')
    owned=set(custom_codepoints);raw=bytearray(core.swizzle(data[start:start+w*h*4],w,h));events=[]
    roles=dict(core.ICONS)
    roles.update({0xF08A:'left_stick',0xF08C:'right_stick',0xF090:'dpad_all'})
    for code,role in roles.items():
        if code not in cells or code in owned or style=='playstation':continue
        source=labels.get(role)
        # Do not infer input settings from artwork. Established labels are final.
        # Clusters/movement are usable when the established binding resolver
        # supplies an explicit source. Never assume WASD after a stick rebind.
        if source is None:continue
        name=select_asset(role,source,style)
        x,y,cw,ch=cells[code]
        if not (0<=x<x+cw<=w and 0<=y<y+ch<=h):raise ValueError('Glyph bounds')
        if style=='keyboard' and source in ('__CLUSTER_LS__','__CLUSTER_RS__','__CLUSTER_DPAD__'):
            prefix={'__CLUSTER_LS__':'ls_','__CLUSTER_RS__':'rs_','__CLUSTER_DPAD__':''}[source]
            patch=artwork.render_cluster([labels.get(prefix+d) for d in ('up','left','down','right')],cw,ch)
            name='approved-cluster:'+prefix
        elif name is None:
            if style!='keyboard':continue
            patch=artwork.render_key(source,cw,ch)
            if patch is None:continue
            name='approved-key:'+str(source)
        else:patch=artwork.render(name,cw,ch)
        for row in range(ch):raw[((y+row)*w+x)*4:((y+row)*w+x+cw)*4]=patch[row*cw*4:(row+1)*cw*4]
        events.append({'codepoint':code,'role':role,'asset':name,'rect':[x,y,cw,ch]})
    out=bytearray(data);out[start:start+w*h*4]=core.swizzle(raw,w,h,True)
    return bytes(out),events


def build_candidate(source, destination, labels, core, *, custom_codepoints=(), fallback_source=None):
    """Offline release candidate. Atomic output, reuse existing generic fallback.

    fallback_source is the existing prompt_font output (including tutorial text
    and rebound unknown keys), never a new copy of graffiti or action textures.
    """
    art=Artwork();original=Path(source).read_bytes()
    base=Path(fallback_source or source).read_bytes()
    original_atlas=core.identify(original);base_atlas=core.identify(base)
    original_doff=struct.unpack_from('<I',original,0x28)[0];base_doff=struct.unpack_from('<I',base,0x28)[0]
    if original_atlas[1:]!=base_atlas[1:] or original_atlas[0]-original_doff!=base_atlas[0]-base_doff:
        raise ValueError('Fallback atlas identity')
    # The legacy generic renderer may have touched an explicitly owned inline
    # cell. Restore the caller's custom base before generic gap filling.
    start,w,h,cells=core.identify(original)
    if custom_codepoints:
        source_raw=core.swizzle(original[start:start+w*h*4],w,h)
        base_start=base_atlas[0]
        fallback_raw=bytearray(core.swizzle(base[base_start:base_start+w*h*4],w,h))
        for code in custom_codepoints:
            if code not in cells:continue
            x,y,cw,ch=cells[code]
            if not (0<=x<x+cw<=w and 0<=y<y+ch<=h):raise ValueError('Custom glyph bounds')
            for row in range(ch):
                a=((y+row)*w+x)*4;b=a+cw*4;fallback_raw[a:b]=source_raw[a:b]
        base=bytearray(base);base[base_start:base_start+w*h*4]=core.swizzle(fallback_raw,w,h,True);base=bytes(base)
    result,events=compose(base,labels,core,art,custom_codepoints=custom_codepoints)
    identity={'version':VERSION,'source_sha256':hashlib.sha256(original).hexdigest(),
              'base_sha256':hashlib.sha256(base).hexdigest(),'art_sha256':art.digest.hexdigest(),
              'labels':labels,'custom_codepoints':sorted(custom_codepoints)}
    meta=dict(identity,cache_key=hashlib.sha256(json.dumps(identity,sort_keys=True).encode()).hexdigest(),
              events=events,runtime_color_validated=RUNTIME_COLOR_VALIDATED)
    dest=Path(destination);dest.parent.mkdir(parents=True,exist_ok=True)
    fd,temp=tempfile.mkstemp(prefix=dest.name+'.',suffix='.part',dir=dest.parent)
    try:
        with os.fdopen(fd,'wb') as f:f.write(result)
        os.replace(temp,dest)
    finally:
        if os.path.exists(temp):os.unlink(temp)
    return meta



CACHE_SCHEMA = 1


def _composition_key(source, fallback, labels, owned, core, art):
    """Content proof for the pure software composition, not a game/cache index.

    Hash executing code, not just source files (also works in frozen launchers).
    Fallback bytes capture the actual Qt font rendering and localized cue edits.
    No stored file times or file IDs stand in for resource/artifact contents.
    """
    import prompt_drawing
    digest=hashlib.sha256()
    for namespace in (globals(), vars(Artwork), vars(prompt_drawing), vars(prompt_drawing.Scene)):
        for name,value in sorted(list(namespace.items())):
            if isinstance(value,types.FunctionType):
                digest.update(name.encode()+marshal.dumps(value.__code__))
                digest.update(repr((value.__defaults__,value.__kwdefaults__)).encode())
    for function in (core.identify,core.swizzle):
        digest.update(marshal.dumps(function.__code__))
        digest.update(repr((function.__defaults__,function.__kwdefaults__)).encode())
    identity=dict(schema=CACHE_SCHEMA,version=VERSION,python=sys.version,
        platform=sys.platform,zlib=zlib.ZLIB_RUNTIME_VERSION,
        source_path=str(Path(source).resolve()),source=hashlib.sha256(Path(source).read_bytes()).hexdigest(),
        fallback=hashlib.sha256(Path(fallback).read_bytes()).hexdigest(),
        artwork=art.digest.hexdigest(),manifests=art.manifests,labels=labels,owned=sorted(owned),
        icons=core.ICONS,key_assets=KEY_ASSETS,xbox_roles=XBOX_ROLES,
        scancodes=SCANCODE_ASSETS,sdl_names=SDL_NAMES,
        font=prompt_drawing.FONT,letters=prompt_drawing.LETTERS,
        code=digest.hexdigest(),color_gate=RUNTIME_COLOR_VALIDATED)
    return hashlib.sha256(json.dumps(identity,sort_keys=True,allow_nan=False).encode()).hexdigest()


def _cached_composition(dest, key):
    """Missing, incomplete, incompatible or corrupt entries always regenerate."""
    try:
        receipt=dest.with_name(dest.name+'.json')
        if receipt.stat().st_size>4096:return False
        meta=json.loads(receipt.read_text(encoding='utf-8'))
        if not isinstance(meta,dict):return False
        if meta.get('schema')!=CACHE_SCHEMA or meta.get('key')!=key:return False
        digest=hashlib.sha256();size=0
        with dest.open('rb') as stream:
            for block in iter(lambda:stream.read(1024*1024),b''):
                digest.update(block);size+=len(block)
        return size>0 and size==meta.get('bytes') and digest.hexdigest()==meta.get('sha256')
    except (OSError,ValueError,TypeError):return False


def _publish_composition(candidate, dest, key):
    # Each caller has its own candidate/temp file. Publish the complete output
    # before its receipt. Interrupted publication becomes a miss, never a hit.
    data=candidate.read_bytes()
    meta=dict(schema=CACHE_SCHEMA,key=key,bytes=len(data),sha256=hashlib.sha256(data).hexdigest())
    os.replace(candidate,dest)
    fd,temp=tempfile.mkstemp(prefix=dest.name+'.',suffix='.part',dir=dest.parent)
    try:
        with os.fdopen(fd,'w',encoding='utf-8') as stream:json.dump(meta,stream,sort_keys=True)
        os.replace(temp,dest.with_name(dest.name+'.json'))
    finally:
        if os.path.exists(temp):os.unlink(temp)


def build(game,user,language,labels,core):
    """Drop-in prompt_font.build integration, retaining its existing mount path.

    This isolated candidate genuinely selects approved artwork, while its
    release qualification remains False. Validate the guest HUD before any
    public activation. PlayStation and invalid-resource fallbacks are retained.
    """
    if not active(user) or labels.get('__style')=='playstation':
        return core._legacy_build(game,user,language,labels)
    source=Path(game)/'art/cache'/('lang_'+language+'_text.xpps')
    if not source.is_file():return []
    directory=Path(user)/'touchpad-prompts';directory.mkdir(parents=True,exist_ok=True)
    owned=tuple(labels.get('__custom_codepoints',()))
    try:
        with tempfile.TemporaryDirectory(prefix='approved-',dir=directory) as tmp:
            fallback=Path(tmp)/source.name
            core.patch(source,fallback,{key:('—' if value is None else value) for key,value in labels.items()})
            candidate=Path(tmp)/('approved-'+source.name)
            # Verify current assets and current fallback before considering reuse.
            # Unknown generator identities retain the original full-generation path.
            art=Artwork()
            try:key=_composition_key(source,fallback,labels,owned,core,art)
            except (TypeError,ValueError,AttributeError):key=None
            if key is not None:
                dest=directory/('approved-c1-'+key+'-'+source.name)
                if len(os.fsencode(dest.resolve()))>=512:return core._legacy_build(game,user,language,labels)
                if not _cached_composition(dest,key):
                    build_candidate(source,candidate,labels,core,custom_codepoints=owned,fallback_source=fallback)
                    _publish_composition(candidate,dest,key)
            else:
                meta=build_candidate(source,candidate,labels,core,custom_codepoints=owned,fallback_source=fallback)
                dest=directory/('approved-'+meta['cache_key'][:32]+'-'+source.name)
                if len(os.fsencode(dest.resolve()))>=512:return core._legacy_build(game,user,language,labels)
                os.replace(candidate,dest)
        print('Approved prompts: selected; style='+str(labels.get('__style','keyboard'))+
              '; language='+language+'; atlas='+source.name+'; asset_digest='+art.digest.hexdigest()+
              '; output='+dest.name+'; runtime_color_validated='+str(RUNTIME_COLOR_VALIDATED),flush=True)
        return ['--mount','/app0/art/cache/'+source.name+'='+str(dest.resolve())]
    except (OSError,ValueError,KeyError,struct.error,zlib.error) as error:
        print('Approved prompts: original profile retained ('+str(error)+')',flush=True)
        return core._legacy_build(game,user,language,labels)
