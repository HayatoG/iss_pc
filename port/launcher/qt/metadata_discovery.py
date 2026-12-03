# SPDX-License-Identifier: GPL-2.0-or-later
"""Bounded deferred discovery; UI-owned state, one worker, one replaceable pending request.
The host supplies its existing timer/thread/queued-signal facilities. No Qt or game imports here.
"""
import time
import types
from pathlib import Path

class Discovery:
    def __init__(self, defer, submit, deliver, publish, trace=False):
        self.defer, self.submit, self.deliver, self.publish = defer, submit, deliver, publish
        self.trace = trace
        self.context = None
        self.version = 0
        self.pending = None
        self.busy = self.scheduled = self.closed = False
        self.snapshot = None
        self.counts = dict(requests=0, started=0, completed=0, rejected=0, reused=0,
                           worker_wall_ns=0, worker_cpu_ns=0, publish_wall_ns=0)

    def request(self, context, collect, force=False):
        if self.closed: return
        self.counts['requests'] += 1
        if not force and context == self.context and self.snapshot is not None:
            self.counts['reused'] += 1
            self.publish(self.snapshot)
            return
        self.context = context
        self.version += 1
        self.snapshot = None
        self.pending = (self.version, context, collect)
        if not self.scheduled:
            self.scheduled = True
            self.defer(self._drain)

    def _drain(self):
        self.scheduled = False
        if self.closed or self.busy or self.pending is None: return
        version, context, collect = self.pending
        self.pending = None
        self.busy = True
        self.counts['started'] += 1
        trace = self.trace
        def work():
            wall = time.perf_counter_ns() if trace else 0
            cpu = time.thread_time_ns() if trace else 0
            try: result = collect()
            except Exception as error: result = {'errors': {'discovery': type(error).__name__}}
            if not self.closed:
                try:
                    self.deliver((version, context, result,
                        time.perf_counter_ns()-wall if trace else 0,
                        time.thread_time_ns()-cpu if trace else 0))
                except RuntimeError:  # Qt receiver may already have been destroyed during shutdown
                    pass
        self.submit(work)

    def receive(self, payload):
        version, context, result, wall, cpu = payload
        self.busy = False
        self.counts['completed'] += 1
        self.counts['worker_wall_ns'] += wall
        self.counts['worker_cpu_ns'] += cpu
        if self.closed or version != self.version or context != self.context:
            self.counts['rejected'] += 1
        else:
            self.snapshot = result
            started = time.perf_counter_ns() if self.trace else 0
            self.publish(result)
            if self.trace: self.counts['publish_wall_ns'] += time.perf_counter_ns()-started
        if not self.closed and self.pending is not None and not self.scheduled:
            self.scheduled = True
            self.defer(self._drain)

    def close(self):
        self.closed = True
        self.version += 1
        self.pending = self.snapshot = None


def scoped_manager(manager, scoped_userdata):
    """Reuse save_scan_scope's frozen userdata namespace; never mutate shared game globals."""
    namespace = dict(vars(manager))
    namespace['userdata'] = types.SimpleNamespace(**scoped_userdata)
    for name, value in list(namespace.items()):
        if isinstance(value, types.FunctionType) and value.__globals__ is vars(manager):
            fn = types.FunctionType(value.__code__, namespace, value.__name__, value.__defaults__, value.__closure__)
            fn.__kwdefaults__ = value.__kwdefaults__
            namespace[name] = fn
    scoped = types.SimpleNamespace(**namespace)
    original = scoped.list_slots
    def list_slots(data):
        paths = {}
        slot_dirs = scoped.userdata.slot_dirs
        def capture(folder):
            entries = slot_dirs(folder)
            for uid, name, path in entries: paths[uid+'/'+name] = path.with_name(name+'.sce_sys')
            return entries
        scoped.userdata.slot_dirs = capture
        try: rows = original(data)
        finally: scoped.userdata.slot_dirs = slot_dirs
        return [dict(row, _sys_dir=paths.get(row['id'])) for row in rows]
    scoped.list_slots = list_slots
    return scoped


def latest_title(slots, data, manager):
    """Reuse discovered slot paths; no second savedata rglob. Select by PARAM file mtime,
    not the game's saved timestamp. The snapshot is scoped to the active game's slots.
    """
    newest = None
    for slot in slots:
        # Exact paths were recorded during the existing slot_dirs pass (see host capture).
        folder = slot.get('_sys_dir')
        if folder is None: continue
        for name in ('param.bin', 'param.sfo'):
            path = Path(folder)/name
            try:
                stamp = path.stat().st_mtime_ns
                if newest is None or stamp > newest[0]: newest = (stamp, path)
            except OSError: pass
    if newest is None: return None
    try: return manager.display_title(manager.read_param(newest[1].read_bytes())) or None
    except (OSError, ValueError): return None


def collect_snapshot(data, game_dir, game, manager, trophy_module, addons, options, probes):
    result = dict(slots=[], backups=[], dlc=[], trophies=[], options=[], save=None, running=False, errors={})
    for key, operation in (
        ('running', lambda: probes['running']() if 'running' in probes else manager.game_running()),
        ('slots', lambda: manager.list_slots(data)),
        ('backups', lambda: manager.list_backups(data)),
        ('dlc', lambda: addons.found(data/'dlc')),
        ('trophies', lambda: probes['trophies']() if 'trophies' in probes else
             trophy_module.showcase(game_dir, data, game) if game_dir and game in trophy_module.GAMES else []),
        ('options', options)):
        try: result[key] = operation()
        except Exception as error: result['errors'][key] = type(error).__name__
    try:
        result['save'] = probes['save']() if 'save' in probes else latest_title(result['slots'], data, manager)
    except Exception as error: result['errors']['save'] = type(error).__name__
    return result
