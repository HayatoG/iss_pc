import contextlib,importlib.util,io,json,os,pathlib,sqlite3,tempfile,time,unittest
from unittest.mock import Mock,patch
from PySide6.QtCore import QCoreApplication
from PySide6.QtGui import QGuiApplication
import sys as _sys,pathlib as _pl
_PORT=_pl.Path(__file__).resolve().parents[1];_sys.path[:0]=[str(_PORT/'launcher'),str(_PORT/'tests')]  # same layout the other launcher tests use
import paths  # isolates the launcher config folder
import infamous_run,update_install,savemanager
from qt.backend import Backend
from qt import keybindings,logic
from async_metadata import wait_metadata
P=pathlib.Path(__file__).resolve().parents[1];W=P.parents[3]
APP=QGuiApplication.instance() or QGuiApplication([])

class RemapTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.addCleanup(self.tmp.cleanup);self.root=pathlib.Path(self.tmp.name)
        self.cm=patch.dict(os.environ,{'APPDATA':str(self.root/'cfg'),'XDG_CONFIG_HOME':str(self.root/'cfg'),'ISS_USER_DIR':str(self.root/'data')});self.cm.start();self.addCleanup(self.cm.stop)
        probes={'gpu':lambda:('GPU','1.3'),'pad':lambda:None,'problems':lambda:[],'cache':lambda:0,'save':lambda:None,'news':lambda:[],'version':lambda:'fixture','save_fixes':lambda s,st:None,'saves':{'running':lambda:False}}
        self.backend=Backend(settings=dict(infamous_run.DEFAULT_SETTINGS,game_dir='/fixture',ui_language='en_US'),probes=probes)
        self.addCleanup(self.backend.saves.close_metadata)
        from qt.controls import Controls
        self.c=Controls(self.backend)
    def row(self,name):return next(r for r in self.c.keyRows if r.get('control')==name)
    def test_default_is_not_marked_changed(self):self.assertFalse(self.row('cross')['changed'])
    def test_legacy_binding_is_changed_and_preserved(self):
        self.backend.settings['key_map']='cross=Q';self.assertTrue(self.row('cross')['changed']);self.assertEqual(self.row('cross')['keys'],'Q')
    def test_ini_binding_is_changed_and_preserved(self):
        self.c.ini_path().parent.mkdir(parents=True,exist_ok=True);self.c.ini_path().write_text('key_binds=cross=F8\n')
        self.assertTrue(self.row('cross')['changed']);self.assertEqual(self.row('cross')['keys'],'F8')
    def test_unbound_legacy_key_is_changed(self):
        self.backend.settings['key_map']='l1=none';self.assertTrue(self.row('l1')['changed'])
    def test_async_empty_state_does_not_claim_new_game_before_ready(self):
        self.assertEqual('',self.backend.playSubtitle);wait_metadata(self,self.backend);self.assertTrue(self.backend.playSubtitle)
    def test_stale_save_dialog_cannot_apply_to_another_context(self):
        wait_metadata(self,self.backend);calls=[]
        self.backend.saves.ask('fixture','body',[('ok','OK','primary')],{'ok':lambda:calls.append('applied')})
        with patch.object(self.backend.saves,'_metadata_context',return_value=('changed',)):
            with patch.object(self.backend.saves,'reload') as reload:
                self.backend.saves.answer('ok');reload.assert_called_once()
        self.assertEqual(calls,[])

class ProtectionTests(unittest.TestCase):
    def test_save_manager_sees_classic_and_v2(self):
        for name in ['tlg-probe','TLG-PROBE.EXE','tlg-probe-v2','TLG-PROBE-V2.EXE']:
            with self.subTest(name=name):self.assertTrue(savemanager.game_running(lambda:[name]))
        self.assertFalse(savemanager.game_running(lambda:['tlg-probe-helper.exe','python.exe']))
    def test_save_fallback_query_sees_v2(self):
        with patch.object(savemanager.os,'name','nt'),patch.object(savemanager,'_toolhelp_names',return_value=None),patch.object(savemanager.subprocess,'run',return_value=Mock(stdout='"tlg-probe-v2.exe","123"\n')) as query:
            self.assertTrue(savemanager.game_running());self.assertIn('IMAGENAME eq tlg-probe*',query.call_args.args[0])
    def test_v2_blocks_save_changes(self):
        with tempfile.TemporaryDirectory() as d,patch.object(savemanager,'_process_names',return_value=['tlg-probe-v2.exe']):
            change=Mock()
            with self.assertRaises(savemanager.SaveError):savemanager.guarded(pathlib.Path(d),change)
            change.assert_not_called()
    def test_updater_rejects_classic_and_v2_processes(self):
        for name in ['tlg-probe.exe','tlg-probe-v2.exe','TLG-PROBE-V2.EXE']:
            with self.subTest(name=name),patch.object(update_install.os,'name','nt'),patch.object(update_install.subprocess,'CREATE_NO_WINDOW',0,create=True),patch.object(update_install.subprocess,'run',return_value=Mock(returncode=0,stdout=f'"{name}","123"\n'.encode())) as query:
                self.assertTrue(update_install.game_running());self.assertIn('IMAGENAME eq tlg-probe*',query.call_args.args[0])
    def test_updater_unknown_process_is_not_a_game(self):
        with patch.object(update_install.os,'name','nt'),patch.object(update_install.subprocess,'CREATE_NO_WINDOW',0,create=True),patch.object(update_install.subprocess,'run',return_value=Mock(returncode=0,stdout=b'"tlg-probe-helper.exe","123"\n')):self.assertFalse(update_install.game_running())
    def test_updater_query_failure_remains_fail_closed(self):
        with patch.object(update_install.os,'name','nt'),patch.object(update_install.subprocess,'CREATE_NO_WINDOW',0,create=True),patch.object(update_install.subprocess,'run',return_value=Mock(returncode=1,stdout=b'')),self.assertRaises(update_install.InstallError):update_install.game_running()
    def test_updater_query_exception_remains_fail_closed(self):
        with patch.object(update_install.os,'name','nt'),patch.object(update_install.subprocess,'CREATE_NO_WINDOW',0,create=True),patch.object(update_install.subprocess,'run',side_effect=OSError('denied')),self.assertRaises(update_install.InstallError):update_install.game_running()

class ScriptTests(unittest.TestCase):
    def test_script_exit_contract(self):
        for statement,code,reason in [('pass',0,''),('raise SystemExit(None)',0,''),('raise SystemExit(7)',7,''),("raise SystemExit('fixture refusal')",1,'fixture refusal'),("raise RuntimeError('fixture exception')",1,'fixture exception')]:
            with self.subTest(statement=statement),tempfile.TemporaryDirectory() as d,contextlib.redirect_stderr(io.StringIO()) as error:
                script=pathlib.Path(d)/'fixture.py';script.write_text(statement)
                with patch.object(infamous_run,'attach_stdio'),patch.object(infamous_run.sys,'argv',[]),patch.object(infamous_run.sys,'path',list(infamous_run.sys.path)):
                    self.assertEqual(infamous_run.run_script([str(script)]),code)
                self.assertIn(reason,error.getvalue())

# The xpps generator resource-lifetime counterexample that lived here is corrected (jobs.Index.close/release_maps)
# and covered by test_xpps_jobs.IndexLifetime.


class RealTasklistFilter(unittest.TestCase):
    """The tasklist filter must be accepted by the real tasklist (a wildcard inside the value, e.g. 'tlg-probe*.exe', is
    rejected with 'The search filter cannot be recognized' and made the updater fail closed forever)."""
    @unittest.skipUnless(os.name=='nt','Windows tasklist')
    def test_updater_filter_is_accepted_and_idle_is_false(self):
        import subprocess
        seen=[]
        real=subprocess.run
        def spy(cmd,*a,**k):
            seen.append(cmd);return real(cmd,*a,**k)
        with patch.object(update_install.subprocess,'run',side_effect=spy):
            self.assertFalse(update_install.game_running())   # nothing of ours runs in the test environment
        self.assertTrue(seen and seen[0][0]=='tasklist')
        flt=seen[0][seen[0].index('/FI')+1]
        self.assertNotIn('*.',flt)
        self.assertEqual(real(seen[0],capture_output=True,timeout=10).returncode,0)
    @unittest.skipUnless(os.name=='nt','Windows tasklist')
    def test_savemanager_fallback_filter_is_accepted(self):
        import subprocess
        seen=[]
        real=subprocess.run
        def spy(cmd,*a,**k):
            seen.append(cmd);return real(cmd,*a,**k)
        with patch.object(savemanager,'_toolhelp_names',return_value=None),patch.object(savemanager.subprocess,'run',side_effect=spy):
            self.assertFalse(savemanager.game_running())
        self.assertTrue(seen)
        self.assertEqual(real(seen[0],capture_output=True,timeout=10).returncode,0)
