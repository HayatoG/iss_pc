# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
from PySide6.QtCore import Property,Signal,Slot
from .logic import tlg_run

def make_backend(Base):
 class OverlayAnnouncement(Base):
  overlayAnnouncementChanged=Signal()
  @Property(bool,notify=overlayAnnouncementChanged)
  def showOverlayAnnouncement(self):return not bool(self.settings.get('overlay_announcement_dismissed',False))

  @Slot(bool)
  def dismissOverlayAnnouncement(self,never_again):
   if not never_again:return
   self.settings['overlay_announcement_dismissed']=True
   try:tlg_run.save_settings(self.settings)
   except OSError:
    self.settings.pop('overlay_announcement_dismissed',None)
    return
   self.overlayAnnouncementChanged.emit()

  @Slot()
  def play(self):
   if self.showOverlayAnnouncement:return
   super().play()
 return OverlayAnnouncement
# END FROZEN BASE SOURCE
