# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
# SPDX-License-Identifier: GPL-2.0-or-later
from PySide6.QtCore import Slot
from .logic import tlg_run

def make_controls(Base):
 class Controls(Base):
  def _touch_rows(self):
   rows=super()._touch_rows();pt=self.backend.lang=='pt_BR'
   choices=[('auto','Automatic (at game start)','Automático (ao iniciar o jogo)'),('playstation','Original PlayStation','PlayStation original'),('keyboard','Keyboard & mouse','Teclado e mouse'),('xbox','Xbox controller','Controle Xbox')]
   options=[{'value':k,'label':br if pt else en} for k,en,br in choices]
   style=self.settings.get('touchpad_prompt_style','auto')
   rows.insert(0,self._row('p:touchpad_prompt_style','Ícones de interação no jogo' if pt else 'In-game interaction prompt icons',
    'Escolha PlayStation, teclado e mouse ou Xbox para os ícones de interação, menus e spray. Automático detecta o controle ao iniciar. Reinicie o jogo após alterar esta opção.' if pt else 'Choose PlayStation, keyboard & mouse or Xbox icons for interactions, menus and spray prompts. Automatic detects your controller at launch. Restart the game after changing this setting.',
    'combo',False,style!='auto',options=options,index=next((i for i,o in enumerate(options) if o['value']==style),0)))
   return rows
  @Slot(str,str)
  def setValue(self,rid,value):
   if rid=='p:touchpad_prompt_style':
    if value not in ('auto','playstation','keyboard','xbox'):return
    self.settings['touchpad_prompt_style']=value;tlg_run.save_settings(self.settings);self.rebuild()
   else:super().setValue(rid,value)
 return Controls
# END FROZEN BASE SOURCE
