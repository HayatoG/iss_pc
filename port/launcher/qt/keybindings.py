# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
"""Launcher capture UI using the overlay's per-game tlg.ini key_binds format."""
import os
from pathlib import Path
from PySide6.QtCore import Property,Signal,Slot,QTimer,QEvent,Qt
from PySide6.QtGui import QGuiApplication,QKeySequence
import padsettings
from .logic import tlg_run

RESERVED={'F1','Escape','F9','F10','F11','T','G','Y'}
DEFAULTS={k:[v] for k,_,v in padsettings.KEYBOARD_BUTTONS}
DEFAULTS.update(r2=['F','Mouse Left'],l2=['R','Mouse Right'],r3=['C','Mouse Middle'],ls_up=['W'],ls_down=['S'],ls_left=['A'],ls_right=['D'],rs_up=['Up'],rs_down=['Down'],rs_left=['Left'],rs_right=['Right'])
DEFAULTS['options']=['Return']

def parse(spec):
    result={}
    for entry in spec.split(','):
        if not entry.strip():continue
        key,sep,value=entry.partition('=');key=key.strip().lower()
        if not sep or key not in {*DEFAULTS,'touchpad'}:raise ValueError('Invalid binding entry: '+entry)
        if key=='touchpad':key='touchpad_left'
        sources=[s.strip() for s in value.split('|') if s.strip()]
        if not sources or len(sources)>8:raise ValueError('Invalid binding sources: '+entry)
        result[key]=[] if value.strip().lower()=='none' else sources
    return result

def key_name(event):
    key=int(event.key());vk=int(event.nativeVirtualKey())
    if event.modifiers() & Qt.KeypadModifier and ord('0')<=key<=ord('9'):return 'Keypad '+chr(key)
    if ord('A')<=key<=ord('Z') or ord('0')<=key<=ord('9'):return chr(key)
    if int(Qt.Key_F1)<=key<=int(Qt.Key_F35):return 'F'+str(key-int(Qt.Key_F1)+1)
    names={Qt.Key_Escape:'Escape',Qt.Key_Return:'Return',Qt.Key_Enter:'Keypad Enter',Qt.Key_Space:'Space',Qt.Key_Tab:'Tab',Qt.Key_Backspace:'Backspace',Qt.Key_Up:'Up',Qt.Key_Down:'Down',Qt.Key_Left:'Left',Qt.Key_Right:'Right',Qt.Key_Home:'Home',Qt.Key_End:'End',Qt.Key_PageUp:'PageUp',Qt.Key_PageDown:'PageDown',Qt.Key_Insert:'Insert',Qt.Key_Delete:'Delete',Qt.Key_CapsLock:'CapsLock',Qt.Key_NumLock:'Numlock',Qt.Key_ScrollLock:'ScrollLock',Qt.Key_Print:'PrintScreen',Qt.Key_Pause:'Pause',Qt.Key_Minus:'-',Qt.Key_Equal:'=',Qt.Key_BracketLeft:'[',Qt.Key_BracketRight:']',Qt.Key_Backslash:'\\',Qt.Key_Semicolon:';',Qt.Key_Apostrophe:"'",Qt.Key_Period:'.',Qt.Key_Slash:'/',Qt.Key_QuoteLeft:'`'}
    for q,name in [(Qt.Key_Shift,'Shift'),(Qt.Key_Control,'Ctrl'),(Qt.Key_Alt,'Alt'),(Qt.Key_Meta,'GUI')]:
        if key==int(q):return ('Right ' if vk in (0xA1,0xA3,0xA5,0x5C) else 'Left ')+name
    if event.modifiers() & Qt.KeypadModifier and ord('0')<=key<=ord('9'):return 'Keypad '+chr(key)
    return names.get(key,'')

def make_controls(Base):
 class Controls(Base):
    rebindChanged=Signal()
    def __init__(self,backend):
        self._binding_open=False;self._capture=False;self._control='';self._candidate=None;self._binding_error='';self._binding_signature=None
        super().__init__(backend)
        QGuiApplication.instance().installEventFilter(self)
        backend.profileChanged.connect(self.cancelRebind)
        self._binding_timer=QTimer(self);self._binding_timer.setInterval(1000);self._binding_timer.timeout.connect(self.refreshBindings);self._binding_timer.start()
    def trb(self,en,pt):return pt if self.backend.lang=='pt_BR' else en
    def draft_info(self):
        entries,errors,messages=super().draft_info()
        blocked=[name for _,sources in entries for name in sources or [] if name.upper() in RESERVED or name.lower() in ('esc','escape')]
        if blocked:
            errors.append(('reserved',','.join(blocked)))
            messages.append(dict(tone='bad',text=self.trb('Reserved keys cannot be remapped: ','Teclas reservadas não podem ser remapeadas: ')+', '.join(blocked)))
        return entries,errors,messages
    def baseBindings(self):
        values={k:list(v) for k,v in DEFAULTS.items()}
        spec=os.environ.get('TLG_KEY_MAP') or os.environ.get('ISS_KEY_MAP') or self.settings.get('key_map','') or self.ini().get('key_map','')
        try:values.update(parse(str(spec)))
        except ValueError:pass
        return values
    def bindings(self):
        values=self.baseBindings()
        try:values.update(parse(self.ini().get('key_binds','')))
        except ValueError:pass
        return values
    @Slot()
    def refreshBindings(self):
        signature=(str(self.ini_path()),self.ini().get('key_binds',''),self.settings.get('key_map',''))
        if signature!=self._binding_signature:
            self._binding_signature=signature;self.changed.emit()
    @Property('QVariantList',notify=Base.changed)
    def keyRows(self):
        values=self.bindings();base=DEFAULTS;rows=[]  # Changed means non-default, including legacy remaps.
        for group,label,glyph in [('ls',self.t('pad_left_stick'),'ls'),('rs',self.t('pad_right_stick'),'rs')]:
            directions=['up','down','left','right'];parts=[group+'_'+d for d in directions]
            rows.append(dict(name=label,keys=' / '.join(' | '.join(values[k]) or '—' for k in parts),fixed=False,changed=any(values[k]!=base[k] for k in parts),glyph=glyph,control=group))
        for control,_,_ in padsettings.KEYBOARD_BUTTONS:
            rows.append(dict(name=self.t('pad_btn_'+control),keys=' | '.join(values[control]) or self.t('ctl_key_none'),fixed=False,changed=values[control]!=base[control],glyph=control,control=control))
        for label,key,glyph in [('pad_sensor_right','T','tilt_right'),('pad_sensor_left','G','tilt_left'),('pad_sensor_shake','Y','shake')]:
            rows.append(dict(name=self.t(label),keys=key,fixed=True,changed=False,glyph=glyph,control=''))
        return rows
    @Property(bool,notify=rebindChanged)
    def rebindOpen(self):return self._binding_open
    @Property(bool,notify=rebindChanged)
    def captureArmed(self):return self._capture
    @Property(bool,notify=rebindChanged)
    def bindingReady(self):return self._candidate is not None and not self._capture
    @Property(str,notify=rebindChanged)
    def bindingTitle(self):
        for row in self.keyRows:
            if row['control']==self._control:return row['name']
            if self._control.startswith(('ls_','rs_')) and row['control']==self._control[:2]:
                return row['name']+' · '+next(d['label'] for d in self.bindingDirections if d['active'])
        return self._control
    @Property(str,notify=rebindChanged)
    def bindingCandidate(self):return ' | '.join(self._candidate) if self._candidate else self.trb('No key','Sem tecla')
    @Property(str,notify=rebindChanged)
    def bindingProblem(self):return self._binding_error
    @Property('QVariantList',notify=rebindChanged)
    def bindingDirections(self):
        if not self._control.startswith(('ls_','rs_')):return []
        group=self._control[:2]
        names=[('up','Forward','Para frente'),('down','Back','Para trás'),('left','Left','Esquerda'),('right','Right','Direita')] if group=='ls' else [('up','Up','Cima'),('down','Down','Baixo'),('left','Left','Esquerda'),('right','Right','Direita')]
        return [dict(control=group+'_'+d,label=self.trb(en,pt),active=self._control==group+'_'+d) for d,en,pt in names]
    @Slot(str)
    def beginRebind(self,control):
        if self.backend.playState!='idle':return
        if control in ('ls','rs'):control+='_up'
        if control not in DEFAULTS:return
        self._control=control;self._binding_open=True;self._capture=True;self._candidate=None;self._binding_error='';self.rebindChanged.emit()
    @Slot()
    def cancelRebind(self):
        self._binding_open=False;self._capture=False;self._candidate=None;self._binding_error='';self.rebindChanged.emit()
    @Slot()
    def captureAgain(self):self._capture=True;self._candidate=None;self._binding_error='';self.rebindChanged.emit()
    @Slot()
    def defaultBinding(self):self._candidate=list(self.baseBindings()[self._control]);self._capture=False;self._binding_error='';self.rebindChanged.emit()
    @Slot()
    def clearBinding(self):self._candidate=[];self._capture=False;self._binding_error='';self.rebindChanged.emit()
    def eventFilter(self,watched,event):
        if self._binding_open and self._capture and event.type() in (QEvent.KeyPress,QEvent.KeyRelease,QEvent.ShortcutOverride):
            if event.type()==QEvent.KeyPress and not event.isAutoRepeat():
                name=key_name(event)
                if name=='Escape':self.cancelRebind()
                elif name in RESERVED:self._binding_error=self.trb('F1, Esc, F9–F11 and T/G/Y are reserved. Choose another key.','F1, Esc, F9–F11 e T/G/Y são reservadas. Escolha outra tecla.');self.rebindChanged.emit()
                elif not name or any(c in name for c in ',|'):
                    self._binding_error=self.trb('This key cannot be saved in the game binding format. Choose another key.','Esta tecla não pode ser gravada no formato do jogo. Escolha outra tecla.');self.rebindChanged.emit()
                else:
                    self._candidate=[name];self._capture=False
                    shared=[k for k,v in self.bindings().items() if k!=self._control and name in v]
                    self._binding_error=self.trb('Also used by: ','Também usada por: ')+', '.join(shared) if shared else ''
                    self.rebindChanged.emit()
            event.accept();return True
        return super().eventFilter(watched,event)
    @Slot()
    def saveBinding(self):
        if not self.bindingReady or not self._binding_open:return
        try:
            if any(name in RESERVED for name in self._candidate):raise ValueError('Reserved key')
            data=self.ini();overrides=parse(data.get('key_binds',''))
            if self._candidate==self.baseBindings()[self._control]:overrides.pop(self._control,None)
            else:overrides[self._control]=list(self._candidate)
            spec=','.join(k+'='+('|'.join(v) if v else 'none') for k,v in overrides.items())
            if len(spec.encode('utf-8'))>1023:raise ValueError(self.trb('Too many bindings. Shorten the mapping first.','Há muitos vínculos. Reduza o mapeamento primeiro.'))
            # Preserve every unrelated setting and use an atomic replace in this game's data folder.
            path=Path(self.ini_path());path.parent.mkdir(parents=True,exist_ok=True)
            lines=path.read_text(encoding='utf-8').splitlines() if path.exists() else ['# tlg settings']
            lines=[line for line in lines if line.split('=',1)[0].strip()!='key_binds']
            if spec:lines.append('key_binds='+spec)
            temp=path.with_name(path.name+'.rebind-'+str(os.getpid())+'.tmp')
            try:
                temp.write_text('\n'.join(lines)+'\n',encoding='utf-8');os.replace(temp,path)
            finally:
                if temp.exists():temp.unlink()
            self.cancelRebind();self.refreshBindings();self.changed.emit()
        except (OSError,ValueError) as error:self._binding_error=str(error);self.rebindChanged.emit()
 return Controls
# END FROZEN BASE SOURCE
