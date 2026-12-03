# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
"""Read-only metadata caches, invalidated by source file/directory signatures."""
import os

def signature(path):
 try:
  s=os.stat(path);return (s.st_size,s.st_mtime_ns,s.st_ctime_ns,getattr(s,'st_ino',0))
 except OSError:return None

def cache_icons(original):
 cache={}
 def icon_files(game_dir,user_dir,title='CUSA00223',count=48):
  archive=os.path.join(str(game_dir),'sce_sys','trophy','trophy00.trp')
  folder=os.path.join(str(user_dir),'trophies',title,'icons')
  key=(str(game_dir),str(user_dir),title,count,signature(archive),signature(folder),signature(os.path.join(folder,'source.txt')))
  if key in cache:
   paths=cache[key]
   if not paths:return []
   # Windows directory timestamps may lag deletions. One directory listing is
   # cheaper than stat-ing every icon and also detects missing files immediately.
   try:
    with os.scandir(folder) as entries:names={entry.name for entry in entries if entry.is_file()}
    if all(os.path.basename(path) in names for path in paths):return list(paths)
   except OSError:pass
  result=original(game_dir,user_dir,title,count)
  # Extraction can change the folder/marker; publish under the final signature.
  key=(str(game_dir),str(user_dir),title,count,signature(archive),signature(folder),signature(os.path.join(folder,'source.txt')))
  if len(cache)>=32:cache.clear()
  cache[key]=tuple(result);return list(result)
 return icon_files

def cache_options(original):
 cache={}
 def enrich_game_options(options,settings,run_module,trophy_module):
  base=run_module.userdata.user_dir(run_module.PORT_DIR)
  folders=settings.get('game_dirs') or {};active=settings.get('game','second_son');parts=[]
  for item in options:
   game=item['value'];folder=settings.get('game_dir','') if game==active else folders.get(game,'')
   title=trophy_module.GAMES[game][0];sub=run_module.GAMES[game]['user_sub']
   user=os.path.join(str(base),sub) if sub else str(base)
   record=os.path.join(user,'trophies',title)
   parts.append((game,item.get('label'),str(folder),signature(os.path.join(str(folder),'sce_sys','icon0.png')) if folder else None,signature(os.path.join(record,'all-saves.json')),signature(os.path.join(record,'earned.json'))))
  key=(str(base),tuple(parts))
  if key not in cache:
   if len(cache)>=32:cache.clear()
   cache[key]=original(options,settings,run_module,trophy_module)
  return [dict(row,trophyMedals=dict(row.get('trophyMedals',{}))) for row in cache[key]]
 return enrich_game_options


def cache_preset_targets(original,namespace):
 cache={}
 def preset_targets(preset_id):
  # Catalogue inputs are immutable for the process; tuned choices depend on detected hardware.
  hardware=tuple(sorted(namespace['HARDWARE'].items()))
  key=(preset_id,hardware)
  if key not in cache:
   if len(cache)>=128:cache.clear()
   settings,items=original(preset_id);cache[key]=(dict(settings),dict(items))
  settings,items=cache[key]
  return dict(settings),dict(items)
 return preset_targets
# END FROZEN BASE SOURCE
