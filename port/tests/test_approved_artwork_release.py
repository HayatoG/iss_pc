"""Synthetic packaging fixtures only; never substitutes for runtime qualification."""
import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

HERE=Path(__file__).resolve().parent
PACKAGING=HERE.parent/'packaging'
if not (PACKAGING/'check_approved_artwork.py').is_file():
    PACKAGING=HERE/'source/port/packaging'
spec=importlib.util.spec_from_file_location('artwork_check',PACKAGING/'check_approved_artwork.py')
check=importlib.util.module_from_spec(spec);spec.loader.exec_module(check)


class PublicDefault(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory();self.addCleanup(self.tmp.cleanup)
        self.root=Path(self.tmp.name);self.port=self.root/'port';self.stage=self.root/'stage'
        self.launcher=self.port/'launcher';self.pack=self.port/'packaging'
        self.pack.mkdir(parents=True);self.launcher.mkdir(parents=True)
        for name in check.INPUTS:(self.launcher/name).write_text('RUNTIME_COLOR_VALIDATED = True\n' if name=='approved_prompts.py' else '# synthetic fixture\n')
        assets=self.launcher/'approved_prompt_assets';assets.mkdir()
        hashes={}
        for i in range(174):
            name=f'fixture/{i}.png';p=assets/name;p.parent.mkdir(exist_ok=True)
            p.write_bytes(f'not real artwork: fixture{i}'.encode());hashes[name]=check.digest(p)
            target=self.stage/'_internal/approved_prompt_assets'/name;target.parent.mkdir(parents=True,exist_ok=True);target.write_bytes(p.read_bytes())
        (assets/'SHA256.json').write_text(json.dumps(hashes))
        for name in ('keyboard_scancode_assets.json','sdl_key_names.json','letter-contours.json','prompt_drawing.py','OFL-Barlow.txt'):
            if not (self.launcher/name).exists():(self.launcher/name).write_text('fixture')
            (self.stage/'_internal'/name).write_bytes((self.launcher/name).read_bytes())
        exes=('inFAMOUS Second Son.exe','inFAMOUS Second Son (classic).exe')
        for name in exes:(self.stage/name).write_bytes(b'not a real executable')
        self.evidence={'schema':1,'status':'qualified','source_sha256':{n:check.digest(self.launcher/n) for n in check.INPUTS},
          'asset_manifest_sha256':check.digest(assets/'SHA256.json'),
          'support_policy':dict(check.SUPPORT_POLICY),
          'executable_sha256':{'inFAMOUS Second Son.exe':check.digest(self.stage/'inFAMOUS Second Son.exe')},
          'games':{g:{c:True for c in check.CHECKS} for g in ('second_son','first_light')},
          'second_son_runtime_languages':['english','spanish']}
        (self.stage/'README-player.md').write_text('The Classic launcher is a legacy, unsupported option.')
        self.save()
        self.frozen=mock.patch.object(check,'frozen_state',return_value=(True,False));self.frozen.start();self.addCleanup(self.frozen.stop)

    def save(self):
        (self.pack/'approved-artwork-qualification.json').write_text(json.dumps(self.evidence))

    def verify(self):check.verify_public_default(self.port,self.stage)

    def test_fully_qualified_fixture_needs_no_player_config_or_marker(self):self.verify()

    def test_disabled_source_rejected_even_with_assets(self):
        (self.launcher/'approved_prompts.py').write_text('RUNTIME_COLOR_VALIDATED = False\n')
        with self.assertRaisesRegex(ValueError,'not runtime-qualified'):self.verify()

    def test_pending_record_rejected(self):
        self.evidence['status']='pending';self.save()
        with self.assertRaisesRegex(ValueError,'pending'):self.verify()

    def test_changed_implementation_rejected(self):
        (self.launcher/'prompt_font.py').write_text('# changed')
        with self.assertRaisesRegex(ValueError,'source changed'):self.verify()

    def test_each_game_requires_all_checks(self):
        for game in self.evidence['games']:
            for field in check.CHECKS:
                with self.subTest(game=game,field=field):
                    self.evidence['games'][game][field]=False;self.save()
                    with self.assertRaisesRegex(ValueError,'Incomplete'):self.verify()
                    self.evidence['games'][game][field]=True

    def test_no_english_pass_inferred_from_spanish(self):
        self.evidence['second_son_runtime_languages']=['spanish'];self.save()
        with self.assertRaisesRegex(ValueError,'English and Spanish'):self.verify()

    def test_missing_or_changed_packaged_png_rejected(self):
        path=self.stage/'_internal/approved_prompt_assets/fixture/0.png';path.write_bytes(b'wrong')
        with self.assertRaisesRegex(ValueError,'packaged artwork'):self.verify()

    def test_stale_launcher_rejected(self):
        (self.stage/'inFAMOUS Second Son.exe').write_bytes(b'old')
        with self.assertRaisesRegex(ValueError,'not the runtime-qualified artifact'):self.verify()

    def test_compiled_disabled_or_private_path_rejected(self):
        for result in ((False,False),(True,True)):
            with self.subTest(result=result),mock.patch.object(check,'frozen_state',return_value=result):
                with self.assertRaisesRegex(ValueError,'disabled/private'):self.verify()

    def test_missing_dependency_rejected(self):
        (self.stage/'_internal/OFL-Barlow.txt').write_text('changed')
        with self.assertRaisesRegex(ValueError,'artwork dependency'):self.verify()

    def test_private_marker_cannot_leak_into_public_release(self):
        (self.stage/'ENABLE-UNVALIDATED-APPROVED-PROMPTS.txt').touch()
        with self.assertRaisesRegex(ValueError,'Private artwork marker'):self.verify()

    def test_public_zip_hook_precedes_output_creation(self):
        source=(PACKAGING/'make_release_zip.py').read_text(encoding='utf-8')
        self.assertLess(source.index('verify_for_channel(port'),source.index('destination.parent.mkdir'))

    def test_classic_is_not_required_to_be_qualified(self):
        # Classic may keep the closed artwork gate and carries no attestation: primary qualification still passes.
        def state(path):return (True,False) if Path(path).name=='inFAMOUS Second Son.exe' else (False,False)
        with mock.patch.object(check,'frozen_state',side_effect=state):self.verify()

    def test_classic_cannot_be_attested_as_qualified(self):
        self.evidence['executable_sha256']['inFAMOUS Second Son (classic).exe']=check.digest(self.stage/'inFAMOUS Second Son (classic).exe');self.save()
        with self.assertRaisesRegex(ValueError,'Classic launcher must not be attested'):self.verify()

    def test_missing_support_policy_rejected(self):
        del self.evidence['support_policy'];self.save()
        with self.assertRaisesRegex(ValueError,'support policy'):self.verify()
        self.evidence['support_policy']={'primary_launchers':['inFAMOUS Second Son'],'classic':'supported'};self.save()
        with self.assertRaisesRegex(ValueError,'support policy'):self.verify()

    def test_classic_with_private_module_rejected(self):
        def state(path):return (True,True) if 'classic' in Path(path).name else (True,False)
        with mock.patch.object(check,'frozen_state',side_effect=state):
            with self.assertRaisesRegex(ValueError,'Classic launcher retains a private'):self.verify()

    def test_readme_must_label_classic_unsupported(self):
        (self.stage/'README-player.md').write_text('Use the Classic launcher if the new one fails.')
        with self.assertRaisesRegex(ValueError,'legacy unsupported'):self.verify()

    def test_stale_primary_still_rejected_when_classic_is_fine(self):
        (self.stage/'inFAMOUS Second Son.exe').write_bytes(b'old')
        with self.assertRaisesRegex(ValueError,'not the runtime-qualified artifact'):self.verify()

class OwnerStableChannel(unittest.TestCase):
    """A stable release by owner decision: recorded, tied to one release name, never a qualification claim."""
    save=PublicDefault.save
    verify=PublicDefault.verify

    def setUp(self):
        PublicDefault.setUp(self)
        (self.launcher/'approved_prompts.py').write_text('RUNTIME_COLOR_VALIDATED = False\n\n\ndef active(user):\n    return True\n')
        self.evidence['status']='pending'
        self.evidence['owner_stable_authorization']={'scope':'stable-without-colour-qualification','release':'1.5','authorized_by':'owner',
                                                     'authorized_utc':'2026-12-05','runtime_color_validated':False,'basis':'owner decision'}
        self.save()

    def owner(self,release='1.5'):return check.verify_owner_stable(self.port,self.stage,release)

    def test_accepts_the_recorded_decision_for_its_release(self):
        self.assertEqual(self.owner(),'owner-stable')

    def test_other_or_missing_release_name_is_rejected(self):
        for release in ('1.6',''):
            with self.assertRaisesRegex(ValueError,'authorization is for release'):self.owner(release)

    def test_strict_check_and_beta_check_still_reject_the_same_record(self):
        with self.assertRaisesRegex(ValueError,'not runtime-qualified'):self.verify()
        with self.assertRaisesRegex(ValueError,'beta authorization'):check.verify_beta_default(self.port,self.stage)

    def test_claiming_validation_is_rejected(self):
        self.evidence['owner_stable_authorization']['runtime_color_validated']=True;self.save()
        with self.assertRaisesRegex(ValueError,'owner stable authorization'):self.owner()

    def test_channel_reads_the_release_name_from_the_environment(self):
        with mock.patch.dict('os.environ',{'ISS_RELEASE_NAME':'1.5'}):
            self.assertEqual(check.verify_for_channel(self.port,self.stage,'owner-stable'),'owner-stable')


class BetaChannel(unittest.TestCase):
    """Experimental beta channel: authorization + unconditional default, never a qualification claim."""
    save=PublicDefault.save
    verify=PublicDefault.verify

    def setUp(self):
        PublicDefault.setUp(self)
        (self.launcher/'approved_prompts.py').write_text('RUNTIME_COLOR_VALIDATED = False\n\n\ndef active(user):\n    """Selection for every profile."""\n    return True\n')
        self.evidence['status']='pending'
        self.evidence['beta_authorization']={'scope':'experimental-beta-only','authorized_by':'project owner','authorized_utc':'2026-12-03',
                                             'runtime_color_validated':False,'basis':'owner-reported general visual passes'}
        self.save()

    def beta(self):return check.verify_beta_default(self.port,self.stage)

    def test_beta_accepts_a_truthful_authorization_with_the_gate_closed(self):
        self.assertEqual(self.beta(),'beta')

    def test_the_same_fixture_is_still_rejected_by_the_stable_check(self):
        with self.assertRaisesRegex(ValueError,'not runtime-qualified'):self.verify()

    def test_missing_or_untruthful_authorization_is_rejected(self):
        for change in (lambda a:a.pop('basis'),lambda a:a.__setitem__('scope','stable'),lambda a:a.__setitem__('runtime_color_validated',True),lambda a:a.__setitem__('authorized_by','')):
            with self.subTest(change=change):
                self.setUp()
                change(self.evidence['beta_authorization']);self.save()
                with self.assertRaisesRegex(ValueError,'beta authorization'):self.beta()
        self.setUp();del self.evidence['beta_authorization'];self.save()
        with self.assertRaisesRegex(ValueError,'beta authorization'):self.beta()

    def test_a_qualified_status_must_not_ride_the_beta_path(self):
        self.evidence['status']='qualified';self.save()
        with self.assertRaisesRegex(ValueError,'pending record'):self.beta()

    def test_artwork_must_be_the_unconditional_default(self):
        for body in ('    return os.environ.get("ENABLE") == "1"\n','    if user:\n        return True\n    return False\n','    return False\n'):
            with self.subTest(body=body):
                (self.launcher/'approved_prompts.py').write_text('RUNTIME_COLOR_VALIDATED = False\n\n\ndef active(user):\n'+body)
                with self.assertRaisesRegex(ValueError,'unconditional default'):self.beta()

    def test_beta_still_checks_assets_dependencies_private_module_and_marker(self):
        path=self.stage/'_internal/approved_prompt_assets/fixture/0.png';path.write_bytes(b'wrong')
        with self.assertRaisesRegex(ValueError,'packaged artwork'):self.beta()
        path.write_bytes((self.launcher/'approved_prompt_assets/fixture/0.png').read_bytes())
        (self.stage/'_internal/OFL-Barlow.txt').write_text('changed')
        with self.assertRaisesRegex(ValueError,'artwork dependency'):self.beta()
        (self.stage/'_internal/OFL-Barlow.txt').write_bytes((self.launcher/'OFL-Barlow.txt').read_bytes())
        with mock.patch.object(check,'frozen_state',return_value=(False,True)):
            with self.assertRaisesRegex(ValueError,'private artwork module'):self.beta()
        (self.stage/'ENABLE-UNVALIDATED-APPROVED-PROMPTS.txt').touch()
        with self.assertRaisesRegex(ValueError,'Private artwork marker'):self.beta()

    def test_only_the_exact_beta_channel_selects_the_beta_check(self):
        with mock.patch.dict('os.environ',{},clear=False):
            os_env=__import__('os').environ;os_env.pop('ISS_RELEASE_CHANNEL',None)
            with self.assertRaisesRegex(ValueError,'not runtime-qualified'):check.verify_for_channel(self.port,self.stage)
        for value in ('stable','','betaX','release'):
            with self.subTest(value=value),self.assertRaisesRegex(ValueError,'not runtime-qualified'):check.verify_for_channel(self.port,self.stage,value)
        self.assertEqual(check.verify_for_channel(self.port,self.stage,'beta'),'beta')
        with mock.patch.dict('os.environ',{'ISS_RELEASE_CHANNEL':'beta'}):
            self.assertEqual(check.verify_for_channel(self.port,self.stage),'beta')

if __name__=='__main__':unittest.main(verbosity=2)
