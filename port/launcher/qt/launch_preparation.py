# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
"""Visible, thread-safe launch preparation without replacing existing launch logic."""
from PySide6.QtCore import Property, Signal, Slot

def make_backend(Base):
 class LaunchPreparation(Base):
  preparationChanged=Signal()
  preparationUpdate=Signal(str,float,float)

  def __init__(self,*args,**kwargs):
   self._preparation_phase='starting';self._preparation_done=0;self._preparation_total=0
   super().__init__(*args,**kwargs)
   self.preparationUpdate.connect(self._receive_preparation)

  @Slot(str,float,float)
  def _receive_preparation(self,phase,done,total):
   self._preparation_phase=phase;self._preparation_done=done;self._preparation_total=total
   self.preparationChanged.emit()

  @Property(str,notify=preparationChanged)
  def preparationPhase(self):return self._preparation_phase

  @Property(float,notify=preparationChanged)
  def preparationProgress(self):
   return min(1.0,self._preparation_done/self._preparation_total) if self._preparation_total else -1.0

  @Slot()
  def play(self):
   if self.playState=='idle':self._receive_preparation('starting',0,0)
   super().play()

  def _run_game(self):
   import touchpad_prompts
   # The callback belongs to this launch worker, never another game or UI thread.
   touchpad_prompts.set_progress_callback(lambda phase,done,total:self.preparationUpdate.emit(phase,done,total))
   try:return super()._run_game()
   finally:touchpad_prompts.set_progress_callback(None)

 return LaunchPreparation
# END FROZEN BASE SOURCE
