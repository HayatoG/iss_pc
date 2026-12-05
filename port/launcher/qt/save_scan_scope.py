"""Scope background install searches to their originating game and reject stale results."""
import threading,types
from PySide6.QtCore import Signal,Slot
from .logic import userdata,tlg_run

def scoped_userdata():
 namespace=dict(vars(userdata));namespace['_GAME']=dict(userdata._GAME)
 # Helpers must resolve through the same immutable per-search game snapshot.
 for name,value in list(namespace.items()):
  if isinstance(value,types.FunctionType) and value.__globals__ is vars(userdata):
   fn=types.FunctionType(value.__code__,namespace,value.__name__,value.__defaults__,value.__closure__)
   fn.__kwdefaults__=value.__kwdefaults__;namespace[name]=fn
 return namespace

def make_saves(Base):
 class ScopedSaves(Base):
  scopedScanFinished=Signal(int,object)
  def __init__(self,*args,**kwargs):
   self._scan_generation=0;self._scan_context=None
   super().__init__(*args,**kwargs)
   self.scopedScanFinished.connect(self._receive_scoped_scan)

  def reload(self):
   context=(userdata.serial(),str(self.data_dir()))
   if context!=self._scan_context:
    self._scan_context=context;self._scan_generation+=1
    self._found=[];self._scanning=False;self._scanned=False
    if getattr(self,'_dialog',{}):
     self._dialog={};self._handlers={};self.dialogChanged.emit()
   return super().reload()

  @Slot()
  def scan(self):
   if self._scanning:return
   self._scan_generation+=1;generation=self._scan_generation
   self._scanning=True;self.changed.emit()
   context=scoped_userdata();data=self.data_dir();probe=self.probes.get('scan')
   def work():
    try:
     roots=context['candidate_roots'](tlg_run.PORT_DIR)
     found=probe() if probe else context['find_installs'](roots,exclude=[data])
    except Exception:found=[]
    self.scopedScanFinished.emit(generation,found)
   threading.Thread(target=work,daemon=True).start()

  @Slot(int,object)
  def _receive_scoped_scan(self,generation,found):
   if generation!=self._scan_generation:return
   super()._on_scanned(found)

 return ScopedSaves
