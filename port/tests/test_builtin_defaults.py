# SPDX-License-Identifier: GPL-2.0-or-later
"""Real default seeding/catalogue and staged-byte regression tests; no game execution."""
import hashlib,json,os,sys,tempfile,unittest
from pathlib import Path
from unittest import mock
PORT=Path(__file__).resolve().parents[1]
sys.path[:0]=[str(PORT/'launcher'),str(PORT/'scripts'),str(PORT/'packaging')]
import builtin_defaults as defaults
import infamous_run as run
from validate_release import validate_defaults,validate_stage,validate_zip,PackageError

FILES=('iss_godmode.xml','iss_infinite_energy.xml','iss_video_dash_endless.xml')
class DefaultsTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.user=Path(self.tmp.name)
        defaults._done.clear()
    def catalogue(self):
        with mock.patch.dict(os.environ,{},clear=True), \
             mock.patch.object(run,'PORT_DIR',PORT), \
             mock.patch.object(run,'user_dir',return_value=self.user), \
             mock.patch.object(run.mod_patches,'game_app_version',return_value='01.07'), \
             mock.patch.object(run,'camera_build_supported',return_value=False):
            return run.list_mods({'game_dir':str(self.user)})
    def test_blank_profile_real_initialization_and_disabled_catalogue(self):
        rows=self.catalogue()
        for name in FILES:
            self.assertTrue((self.user/'mods'/name).is_file())
            matches=[r for r in rows if r[0].startswith(name+'/')]
            self.assertGreaterEqual(len(matches),1)
            self.assertTrue(all(not row[3] for row in matches))
    def test_existing_profile_preserved_and_missing_mods_repaired(self):
        (self.user/'mods').mkdir()
        existing={'mods/custom.xml':b'<Patch/>','mods/iss_godmode.xml':b'<Patch/>',
                  'mods.json':b'{"enabled":["custom/choice"],"disabled":[]}',
                  'tlg.ini':b'keep settings','savedata/save':b'keep save',
                  'keybindings.json':b'keep bindings'}
        for name,data in existing.items():
            p=self.user/name;p.parent.mkdir(parents=True,exist_ok=True);p.write_bytes(data)
        self.catalogue()
        for name,data in existing.items():self.assertEqual((self.user/name).read_bytes(),data)
        for name in FILES[1:]:self.assertTrue((self.user/'mods'/name).is_file())
    def test_repeat_and_new_launcher_session_preserve_selections(self):
        self.catalogue()
        p=self.user/'mods.json';p.write_bytes(b'{"enabled":["custom/choice"]}')
        before={str(f.relative_to(self.user)):f.read_bytes() for f in self.user.rglob('*') if f.is_file()}
        self.catalogue();defaults._done.clear();self.catalogue()
        self.assertEqual(before,{str(f.relative_to(self.user)):f.read_bytes() for f in self.user.rglob('*') if f.is_file()})
    def test_first_light_isolation(self):
        defaults.seed_missing(PORT,self.user/'first-light',first_light=True)
        self.assertFalse((self.user/'first-light/mods').exists())
        self.assertFalse((self.user/'first-light/mods.json').exists())
        self.catalogue()
        self.assertFalse((self.user/'first-light/mods').exists())
    def test_all_final_staged_defaults_hashes(self):
        base=PORT/'packaging/defaults'
        data={'defaults/'+p.relative_to(base).as_posix():p.read_bytes() for p in base.rglob('*') if p.is_file()}
        validate_defaults(data.__getitem__,set(data))
        for name in data:
            if name.endswith('manifest.json'):continue
            bad=dict(data);bad[name]+=b'changed after staging'
            with self.subTest(name=name),self.assertRaises(PackageError):
                validate_defaults(bad.__getitem__,set(bad))
    def test_stale_inner_manifest_cannot_hide_behind_outer_hashes(self):
        base=PORT/'packaging/defaults'
        data={'defaults/'+p.relative_to(base).as_posix():p.read_bytes() for p in base.rglob('*') if p.is_file()}
        manifest=json.loads(data['defaults/manifest.json'])
        for asset in manifest:
            bad=dict(data);inner=dict(manifest);inner[asset]='0'*64
            bad['defaults/manifest.json']=json.dumps(inner).encode()
            with self.subTest(asset=asset),self.assertRaises(PackageError):
                validate_defaults(bad.__getitem__,set(bad))
    def test_original_crlf_defaults_rejected_with_rehashed_outer_manifests(self):
        import copy
        import zipfile
        import validate_release
        contract=json.loads((PORT/'packaging/release-contract.json').read_text())
        data={row['destination']:(PORT/row['source']).read_bytes()
              for row in contract['copy_files']}
        stale={
            'second-son/PUT-YOUR-DLC-HERE.txt':'e3617736cbbaaf1b6922a53a297743e7f2787bf066a4f8fd3250cff990495b57',
            'first-light/PUT-YOUR-DLC-HERE.txt':'e3617736cbbaaf1b6922a53a297743e7f2787bf066a4f8fd3250cff990495b57',
            'second-son/default-selections.json':'42c002e266a5e0040be7a56363794f4c6b038ec7926fe9f3c0d9c9530b8b26aa',
        }
        def publish(files, current_contract):
            stage=self.user/'stage'
            stage.mkdir(exist_ok=True)
            files=dict(files)
            files['package-files.json']=json.dumps({'schema':1,'files':[
                {'path':name,'size':len(raw),'sha256':hashlib.sha256(raw).hexdigest()}
                for name,raw in sorted(files.items())]}).encode()
            for name,raw in files.items():
                p=stage/name;p.parent.mkdir(parents=True,exist_ok=True);p.write_bytes(raw)
            archive=self.user/'stage.zip'
            with zipfile.ZipFile(archive,'w') as z:
                for name,raw in files.items():z.writestr('package/'+name,raw)
            return stage,archive
        # Positive control proves a complete fixture passes both shared entry points.
        stage,archive=publish(data,contract)
        validate_stage(stage,contract,support=True)
        validate_zip(archive,contract,support=True)
        inner=json.loads(data['defaults/manifest.json'])
        for name,old_hash in stale.items():
            raw=data['defaults/'+name]
            self.assertNotIn(b'\r',raw)
            self.assertEqual(hashlib.sha256(raw.replace(b'\n',b'\r\n')).hexdigest(),old_hash)
            self.assertNotEqual(hashlib.sha256(raw).hexdigest(),old_hash)
            inner[name]=old_hash
        bad=dict(data)
        bad['defaults/manifest.json']=json.dumps(inner,indent=2).encode()
        refreshed=copy.deepcopy(contract)
        new_hash=hashlib.sha256(bad['defaults/manifest.json']).hexdigest()
        refreshed['managed_data']['defaults/manifest.json']=new_hash
        for row in refreshed['copy_files']:
            if row['destination']=='defaults/manifest.json':row['sha256']=new_hash
        stage,archive=publish(bad,refreshed)  # Recompute every update-manifest size/hash too.
        for validator,target in ((validate_stage,stage),(validate_zip,archive)):
            with self.subTest(validator=validator.__name__):
                # Diagnostic control: all outer contract/update checks really pass.
                with mock.patch.object(validate_release,'validate_defaults',return_value=None):
                    validator(target,refreshed,support=True)
                with self.assertRaisesRegex(PackageError,'Bundled default checksum:'):
                    validator(target,refreshed,support=True)
if __name__=='__main__':unittest.main()
