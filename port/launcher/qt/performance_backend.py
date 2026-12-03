# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
"""Refresh a switched game's settings once; retain every refresh notification."""
from .logic import tlg_run

def make_backend(Base):
 class ResponsiveBackend(Base):
  def reload_user(self):
   self.fix_states=tlg_run.experimental_states(self.settings)
   self.fixes.refresh_all()
   # Full refresh publishes property and context notifications once after loading complete state.
   self.refresh()
   if hasattr(self,'saves'):self.saves.reload()
 return ResponsiveBackend
# END FROZEN BASE SOURCE
