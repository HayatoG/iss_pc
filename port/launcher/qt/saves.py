# Full readable module. See verification/compile_sources.py for exact frozen topology.
# BEGIN FROZEN BASE SOURCE
# SPDX-License-Identifier: GPL-2.0-or-later
"""The QObject behind the "Saves and data" screen. All the work is done by userdata.py and
savemanager.py (no Qt there, with their own tests); this class only turns results into texts,
asks for confirmations and keeps the lists for the QML."""
import datetime
import os
import threading
from pathlib import Path

from PySide6.QtCore import Property, QObject, QTimer, QUrl, Signal, Slot

from .logic import savemanager, shader_cache, tlg_run, userdata
import addons  # noqa: E402  (launcher/ is on sys.path, as for logic's imports)


def _local(url):
    return QUrl(url).toLocalFile() if str(url).startswith('file:') else str(url)


class Saves(QObject):
    changed = Signal()
    metadataReady = Signal(object)
    foundScanned = Signal(object)
    dialogChanged = Signal()
    scrollRequested = Signal(int)   # used by the screenshot tool

    def __init__(self, backend, probes=None):
        """probes: optional callables replacing slow/system ones (tests, screenshots):
        'scan' -> list of found installs, 'running' -> bool, 'open' -> called with a path."""
        super().__init__(backend)
        self.backend = backend
        self.probes = probes or {}
        self._found = []
        self._scanning = False
        self._scanned = False
        self._msg, self._tone = '', 'info'
        self._dialog = {}
        self._handlers = {}
        self._running = False
        self._running_epoch = 0
        self._slots, self._backups = [], []
        self.foundScanned.connect(self._on_scanned)
        self.timer = QTimer(self)
        self.timer.setInterval(3000)
        self.timer.timeout.connect(self._poll_running)
        from .metadata_discovery import Discovery
        self._discovery = Discovery(
            lambda fn: QTimer.singleShot(0, fn),
            lambda fn: threading.Thread(target=fn, daemon=True).start(),
            self.metadataReady.emit, self._publish_metadata)
        self.metadataReady.connect(self._receive_metadata)
        self.reload()

    # -- helpers -----------------------------------------------------------------------------
    def t(self, key, **fmt):
        return self.backend.t_(key, **fmt)

    def when(self, stamp):
        if not stamp:
            return '—'
        fmt = '%d/%m/%Y %H:%M' if self.backend.t_.pt() else '%Y-%m-%d %H:%M'
        return datetime.datetime.fromtimestamp(stamp).strftime(fmt)

    def count(self, n):
        return self.t('saves_n_one' if n == 1 else 'saves_n_many', n=n)

    def data_dir(self):
        return tlg_run.user_dir()

    def say(self, text, tone='info'):
        self._msg, self._tone = text, tone
        self.changed.emit()

    def fail(self, error):
        if isinstance(error, userdata.DataError):
            self.say(self.t('err_' + error.key, detail=error.detail), 'bad')
        else:
            self.say(str(error), 'bad')

    def start_timer(self):
        self.timer.start()

    def _poll_running(self):
        self._running_epoch += 1
        now = self.is_running()
        if now != self._running:
            self._running = now
            self.changed.emit()

    def is_running(self):
        if 'running' in self.probes:
            return bool(self.probes['running']())
        return self.backend._play_state != 'idle' or savemanager.game_running()

    def running_now(self):
        """For QML bindings, which are read after every change: the answer of the 3 s timer, not a new
        look at the process list (the probe a test injects is always asked)."""
        if 'running' in self.probes:
            return bool(self.probes['running']())
        return self.backend._play_state != 'idle' or self._running

    def _metadata_context(self):
        return (tlg_run.current_game(), userdata.serial(), str(self.data_dir()),
                self.backend.settings.get('game_dir', ''),
                tuple(sorted((self.backend.settings.get('game_dirs') or {}).items())))

    def reload(self):
        # ScopedSaves.reload retains its existing install-search generation/dialog invalidation.
        context = self._metadata_context()
        if getattr(self, '_dialog', {}) and getattr(self, '_dialog_context', context) != context:
            self._dialog, self._handlers = {}, {}
            self.dialogChanged.emit()
        self._slots, self._backups, self._dlc = [], [], []
        self._metadata_errors = None
        self.backend._clear_metadata()
        self.changed.emit()
        self._discovery.request(context, self._metadata_collector(context), force=True)

    def _metadata_collector(self, context):
        from types import SimpleNamespace
        from .save_scan_scope import scoped_userdata
        from .metadata_discovery import scoped_manager, collect_snapshot
        from .ui_game_options import enrich_game_options
        import trophies
        data = Path(context[2])
        settings = dict(self.backend.settings)
        settings['game_dirs'] = dict(settings.get('game_dirs') or {})
        namespace = scoped_userdata()
        manager = scoped_manager(savemanager, namespace)
        # Capture the base path now: the worker never consults mutable current-game globals.
        base = namespace['user_dir'](tlg_run.PORT_DIR)
        run = SimpleNamespace(PORT_DIR=tlg_run.PORT_DIR, GAMES=tlg_run.GAMES,
                              userdata=SimpleNamespace(user_dir=lambda _port: base))
        options = [dict(value=key) for key in tlg_run.GAMES]
        running_epoch = self._running_epoch
        probes = dict(self.backend.probes)
        if 'running' in self.probes: probes['running'] = self.probes['running']
        def collect():
            return dict(collect_snapshot(data, context[3], context[0], manager, trophies, addons,
                lambda: enrich_game_options(options, settings, run, trophies), probes), running_epoch=running_epoch)
        return collect

    @Slot(object)
    def _receive_metadata(self, payload):
        if self._metadata_context() != self._discovery.context:
            self.reload()  # invalidate before receiving an answer for an externally changed context
        self._discovery.receive(payload)

    def _publish_metadata(self, snapshot):
        slots = snapshot.get('slots', [])
        # Do not overwrite a newer running-state timer answer with an older worker snapshot.
        if snapshot.get('running_epoch', 0) == self._running_epoch:
            self._running = self.backend._play_state != 'idle' or bool(snapshot.get('running'))
        self._slots = [{
            'id': s['id'], 'title': s['title'], 'slot': s['name'], 'kind': s['kind'],
            'kindText': self.t('slot_auto' if s['kind'] == 'auto' else 'slot_user'),
            'when': self.t('saves_modified', date=self.when(s['time'])), 'size': shader_cache.human_size(s['size']),
            'icon': QUrl.fromLocalFile(s['icon']).toString() if s['icon'] else ''} for s in slots]
        self._backups = [{
            'name': b['name'], 'when': self.when(b['time']),
            'info': self.t('backups_line', count=self.count(b['saves']), size=shader_cache.human_size(b['size']))}
            for b in snapshot.get('backups', [])]
        self._dlc = snapshot.get('dlc', [])
        self._metadata_errors = snapshot.get('errors', {})
        self.backend._apply_metadata(snapshot)
        if snapshot.get('errors'):
            self.fail(RuntimeError('Save/trophy metadata unavailable: ' + ', '.join(sorted(snapshot['errors']))))
            self._metadata_message = getattr(self, '_msg', None)
        elif getattr(self, '_metadata_message', None) and self._msg == self._metadata_message:
            self._msg, self._metadata_message = '', None
        self.changed.emit()

    def retranslate_metadata(self):
        if self._discovery.snapshot is not None:
            self._publish_metadata(self._discovery.snapshot)

    def close_metadata(self):
        self._discovery.close()


    # -- properties --------------------------------------------------------------------------------
    @Property(bool, notify=changed)
    def slotsKnown(self):
        return self._metadata_errors is not None and not ({'slots', 'discovery'} & self._metadata_errors.keys())

    @Property(bool, notify=changed)
    def backupsKnown(self):
        return self._metadata_errors is not None and not ({'backups', 'discovery'} & self._metadata_errors.keys())

    @Property(bool, notify=changed)
    def dlcKnown(self):
        return self._metadata_errors is not None and not ({'dlc', 'discovery'} & self._metadata_errors.keys())

    @Property(str, notify=changed)
    def userDir(self):
        return str(self.data_dir())

    @Property(str, notify=changed)
    def sourceText(self):
        return self.t('saves_source_' + userdata.user_dir_source())

    @Property(str, notify=changed)
    def source(self):
        return userdata.user_dir_source()

    @Property(bool, notify=changed)
    def canChange(self):
        return userdata.user_dir_source() != 'env'

    @Property(str, notify=changed)
    def suggestion(self):
        return str(userdata.suggested_dir())

    @Property(bool, notify=changed)
    def running(self):
        return self._running

    @Property(bool, notify=changed)
    def hasSaves(self):
        return bool(self._slots)

    @Property('QVariantList', notify=changed)
    def slots(self):
        return self._slots

    @Property('QVariantList', notify=changed)
    def backups(self):
        return self._backups

    @Property(int, notify=changed)
    def keep(self):
        return savemanager.prefs()['keep']

    @Property(str, notify=changed)
    def extraDir(self):
        return savemanager.prefs()['extra']

    @Property(str, notify=changed)
    def message(self):
        return self._msg

    @Property(str, notify=changed)
    def messageTone(self):
        return self._tone

    @Property(bool, notify=changed)
    def scanning(self):
        return self._scanning

    @Property(bool, notify=changed)
    def scanned(self):
        return self._scanned

    def _others(self):
        here = self.data_dir()
        return [f for f in self._found if not userdata.same_path(f['path'], here)]

    @Property('QVariantList', notify=changed)
    def found(self):
        return [{'path': f['path'], 'text': self.t('saves_found_line', path=f['path'], count=self.count(f['saves']),
                                                    date=self.when(f['newest']))} for f in self._others()]

    @Property(str, notify=changed)
    def homeHint(self):
        """Shown on the Home screen: the current data folder has no saves but another place does.
        The saves it looks for are the selected game's (userdata.set_game, 2026-11-22)."""
        others = self._others()
        if self._slots or not others:
            return ''
        f = others[0]
        return self.t('saves_home_hint', path=f['path'], count=self.count(f['saves']), date=self.when(f['newest']))

    @Property('QVariantMap', notify=dialogChanged)
    def dialog(self):
        return self._dialog

    # -- scan ----------------------------------------------------------------------------------------
    @Slot()
    def scan(self):
        if self._scanning:
            return
        self._scanning = True
        self.changed.emit()

        def work():
            if 'scan' in self.probes:
                found = self.probes['scan']()
            else:
                roots = userdata.candidate_roots(tlg_run.PORT_DIR)
                found = userdata.find_installs(roots, exclude=[self.data_dir()])
            self.foundScanned.emit(found)
        threading.Thread(target=work, daemon=True).start()

    def _on_scanned(self, found):
        self._found = found
        self._scanning, self._scanned = False, True
        self.changed.emit()

    # -- DLC (add-ons): <data folder>/dlc, read by infamous_run.build_env at every start ----------------
    @Property(str, notify=changed)
    def dlcDir(self):
        return str(self.data_dir() / 'dlc')

    @Property('QVariantList', notify=changed)
    def dlcItems(self):
        return getattr(self, '_dlc', [])

    @Slot()
    def openDlcFolder(self):
        path = self.data_dir() / 'dlc'
        try:
            path.mkdir(parents=True, exist_ok=True)
        except OSError:
            pass
        if 'open' in self.probes:
            self.probes['open'](path)
        else:
            tlg_run.open_external(path)
        self.reload()

    @Slot()
    def rescanDlc(self):
        self.reload()

    # -- data folder -----------------------------------------------------------------------------------
    @Slot()
    def openFolder(self):
        path = self.data_dir()
        try:
            path.mkdir(parents=True, exist_ok=True)
        except OSError:
            pass
        if 'open' in self.probes:
            self.probes['open'](path)
        else:
            tlg_run.open_external(path)

    @Slot(str)
    def chooseDir(self, url):
        path = _local(url)
        if path:
            self._switch(Path(path).expanduser(), reset=False)

    @Slot()
    def useSuggested(self):
        self._switch(userdata.suggested_dir(), reset=False)

    @Slot()
    def resetDir(self):
        self._switch(userdata.default_dir(tlg_run.PORT_DIR), reset=True)

    def _switch(self, new, reset):
        if not self.canChange:
            self.say(self.t('saves_env_locked'), 'warn')
            return
        old = self.data_dir()
        if userdata.same_path(old, new):
            if reset:
                userdata.reset_user_dir()
                self._applied(new, None)
            return
        try:
            new.mkdir(parents=True, exist_ok=True)
            probe = new / '.write-test'
            probe.write_text('x')
            probe.unlink()
        except OSError as error:
            self.fail(userdata.DataError('data_not_writable', f'{new}: {error}'))
            return
        old_n = len(userdata.slot_dirs(old / 'savedata'))
        if old_n and not userdata.has_saves(new):
            self.ask(self.t('saves_migrate_title'), self.t('saves_migrate_body', count=self.count(old_n)),
                     [('copy', self.t('saves_copy'), 'primary'), ('nocopy', self.t('saves_dont_copy'), 'ghost'),
                      ('cancel', self.t('saves_cancel'), 'ghost')],
                     {'copy': lambda: self._apply(old, new, reset, True), 'nocopy': lambda: self._apply(old, new, reset, False)})
            return
        self._apply(old, new, reset, False)

    def _apply(self, old, new, reset, copy):
        result = None
        if copy:
            try:
                result = userdata.migrate(old, new)       # copy only; the old folder is untouched
            except (userdata.DataError, OSError) as error:
                self.fail(error if isinstance(error, userdata.DataError) else userdata.DataError('data_copy_failed', str(error)))
                return
        try:
            userdata.reset_user_dir() if reset else userdata.set_user_dir(new)
        except OSError as error:
            self.fail(userdata.DataError('data_not_writable', str(error)))
            return
        self._applied(new, result)

    def _applied(self, new, result):
        self.backend.reload_user()
        self.reload()
        if result:
            self.say(self.t('saves_dir_copied', path=str(new), items=', '.join(result['copied']) or '—',
                            size=shader_cache.human_size(result['bytes'])), 'good')
        elif userdata.has_saves(new):
            self.say(self.t('saves_dir_has_saves', path=str(new)), 'info')
        else:
            self.say(self.t('saves_dir_changed', path=str(new)), 'good')
        self.scan()

    # -- confirmations --------------------------------------------------------------------------------------
    def ask(self, title, body, buttons, handlers, lines=()):
        """Opens the confirmation card. buttons: [(id, label, tone)]; handlers: id -> callable."""
        self._dialog_context = self._metadata_context()
        self._handlers = handlers
        self._dialog = {'open': True, 'title': title, 'body': body, 'lines': list(lines),
                        'buttons': [{'id': i, 'label': l, 'tone': t} for i, l, t in buttons]}
        self.dialogChanged.emit()

    @Slot(str)
    def answer(self, button):
        handler = self._handlers.get(button)
        self._dialog, self._handlers = {}, {}
        self.dialogChanged.emit()
        if handler:
            if self._dialog_context != self._metadata_context():
                self.reload()
                return
            handler()

    # -- backups -----------------------------------------------------------------------------------------------
    def _backup_note(self, result):
        if result and result.get('extra_error'):
            return ' ' + self.t('saves_extra_failed', detail=result['extra_error'])
        return ''

    @Slot()
    def backupNow(self):
        try:
            result = savemanager.backup_now(self.data_dir())
        except userdata.DataError as error:
            self.fail(error)
            return
        self.reload()
        if result['path'] is None:
            self.say(self.t('saves_backup_empty'), 'info')
        elif result['reused']:
            self.say(self.t('saves_backup_reused', name=result['path'].name) + self._backup_note(result), 'info')
        else:
            self.say(self.t('saves_backup_done', name=result['path'].name) + self._backup_note(result), 'good')

    @Slot(str)
    def askRestore(self, name):
        info = next((b for b in savemanager.list_backups(self.data_dir()) if b['name'] == name), None)
        if not info:
            return
        self._restore_target = (name, info['time'], info['saves'], info['size'])
        self.ask(self.t('saves_restore_title'),
                 self.t('saves_restore_body', date=self.when(info['time']), count=self.count(info['saves'])),
                 [('ok', self.t('saves_restore'), 'primary'), ('cancel', self.t('saves_cancel'), 'ghost')],
                 {'ok': lambda: self._restore(name)})

    def _restore(self, name):
        try:
            current = next((b for b in savemanager.list_backups(self.data_dir()) if b['name'] == name), None)
            if current is None or (name, current['time'], current['saves'], current['size']) != self._restore_target:
                raise userdata.DataError('save_bad_slot', name)
            result = savemanager.restore_backup(self.data_dir(), name, running=self.is_running)
        except userdata.DataError as error:
            self.fail(error)
            return
        self.backend.refresh('saves')
        self.reload()
        safety = result['path'].name if result['path'] else '—'
        self.say(self.t('saves_restored', name=safety) + self._backup_note(result), 'good')

    @Slot(int)
    def setKeep(self, n):
        savemanager.set_prefs(keep=n)
        self.changed.emit()

    @Slot(str)
    def chooseExtra(self, url):
        path = _local(url)
        if path:
            savemanager.set_prefs(extra=path)
            self.changed.emit()

    @Slot()
    def clearExtra(self):
        savemanager.set_prefs(extra='')
        self.changed.emit()

    # -- zip / folders ------------------------------------------------------------------------------------------
    @Slot(str)
    def exportAll(self, url):
        self._export(_local(url), None)

    @Slot(str, str)
    def exportSlot(self, slot_id, url):
        self._export(_local(url), [slot_id])

    def _export(self, path, ids):
        if not path:
            return
        if not path.lower().endswith('.zip'):
            path += '.zip'
        try:
            n = savemanager.export_zip(self.data_dir(), path, ids)
        except userdata.DataError as error:
            self.fail(error)
            return
        self.say(self.t('saves_exported', count=self.count(n), path=path), 'good')

    @Slot(str)
    def importZip(self, url):
        path = _local(url)
        if not path:
            return
        try:
            plan = savemanager.plan_from_zip(path)
        except userdata.DataError as error:
            self.fail(error)
            return
        self._ask_import(plan)

    @Slot(int)
    def importFound(self, index):
        others = self._others()
        if not 0 <= index < len(others):
            return
        try:
            plan = savemanager.plan_from_folder(others[index]['path'])
        except userdata.DataError as error:
            self.fail(error)
            return
        self._ask_import(plan)

    def _ask_import(self, plan):
        data = self.data_dir()
        target = savemanager.default_target_uid(data, plan)
        preview = savemanager.import_preview(data, plan, target)
        new = [p for p in preview if not p['exists']]
        old = [p for p in preview if p['exists']]
        lines = [self.t('saves_line_new', title=p['title'], slot=p['slot']) for p in new]
        lines += [self.t('saves_line_replace', old=p['old_title'], date=self.when(p['old_time']), title=p['title'],
                         slot=p['slot']) for p in old]
        buttons, handlers = [], {}
        if old:
            if new:
                buttons.append(('new', self.t('saves_import_new_only'), 'primary'))
                handlers['new'] = lambda: self._import(plan, [], target)
            buttons.append(('all', self.t('saves_import_replace', n=len(old)), 'danger' if new else 'primary'))
            handlers['all'] = lambda: self._import(plan, [p['id'] for p in old], target)
        else:
            buttons.append(('all', self.t('saves_import_all'), 'primary'))
            handlers['all'] = lambda: self._import(plan, [], target)
        buttons.append(('cancel', self.t('saves_cancel'), 'ghost'))
        self.ask(self.t('saves_import_title'),
                 self.t('saves_import_body', new=self.count(len(new)), old=len(old)),
                 buttons, handlers, lines)

    def _import(self, plan, replace, target):
        try:
            result = savemanager.import_plan(self.data_dir(), plan, replace=replace, target_uid=target,
                                             running=self.is_running)
        except userdata.DataError as error:
            self.fail(error)
            return
        self.backend.refresh('saves')
        self.reload()
        self.say(self.t('saves_imported', n=len(result['imported']), r=len(result['replaced']),
                        s=len(result['skipped'])) + self._backup_note(result['backup']), 'good')

    # -- single saves --------------------------------------------------------------------------------------------------
    @Slot(str)
    def duplicate(self, slot_id):
        try:
            new = savemanager.duplicate_slot(self.data_dir(), slot_id, running=self.is_running)
        except userdata.DataError as error:
            self.fail(error)
            return
        self.reload()
        self.say(self.t('saves_duplicated', slot=new.split('/', 1)[1]), 'good')

    @Slot(str)
    def askDelete(self, slot_id):
        info = next((s for s in savemanager.list_slots(self.data_dir()) if s['id'] == slot_id), None)
        if not info:
            return
        self._delete_target = (slot_id, info['title'], info['time'], info['size'])
        self.ask(self.t('saves_delete_title'), self.t('saves_delete_body', title=info['title'], slot=info['name']),
                 [('ok', self.t('saves_delete'), 'danger'), ('cancel', self.t('saves_cancel'), 'ghost')],
                 {'ok': lambda: self._delete(slot_id)})

    def _delete(self, slot_id):
        try:
            current = next((s for s in savemanager.list_slots(self.data_dir()) if s['id'] == slot_id), None)
            if current is None or (slot_id, current['title'], current['time'], current['size']) != self._delete_target:
                raise userdata.DataError('save_bad_slot', slot_id)
            backup = savemanager.delete_slot(self.data_dir(), slot_id, running=self.is_running)
        except userdata.DataError as error:
            self.fail(error)
            return
        self.backend.refresh('saves')
        self.reload()
        name = backup['path'].name if backup and backup['path'] else '—'
        self.say(self.t('saves_deleted', name=name) + self._backup_note(backup), 'good')

    @Slot()
    def dismissMessage(self):
        self._msg = ''
        self.changed.emit()
# END FROZEN BASE SOURCE

from .save_scan_scope import make_saves
Saves=make_saves(Saves)
