# SPDX-License-Identifier: GPL-2.0-or-later
import json, sys, unittest
from pathlib import Path
from unittest import mock

PORT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PORT / "launcher"))
import infamous_run as run


class GameOption(unittest.TestCase):
    def test_no_option_leaves_arguments_alone(self):
        self.assertEqual(run.take_game_option(["60"]), (None, ["60"]))

    def test_separate_value(self):
        self.assertEqual(run.take_game_option(["--game", "/games/iss"]), ("/games/iss", []))

    def test_equals_value(self):
        self.assertEqual(run.take_game_option(["--game=/games/iss", "60"]), ("/games/iss", ["60"]))

    def test_missing_value_is_ignored(self):
        self.assertEqual(run.take_game_option(["--game"]), (None, []))

    def test_restart_keeps_the_folder(self):
        self.assertIn('--game "/my games/iss"', run.restart_command("/my games/iss"))


class QtForPlay(unittest.TestCase):
    def test_no_pyside_is_not_an_error(self):
        with mock.patch.dict(sys.modules, {"PySide6": None, "PySide6.QtGui": None}):
            self.assertIsNone(run.qt_application())


class GameForFolder(unittest.TestCase):
    """The two-game builds: select_game and friends are faked."""
    def select(self, title, saved):
        games = {'second_son': {}, 'first_light': {'titles': ('CUSA00575',)}}
        current, saves = [saved], []
        settings = {'game': saved}
        fakes = {'GAMES': games, 'game_title': lambda path: title, 'current_game': lambda: current[0],
                 'select_game': lambda s: current.__setitem__(0, s['game']),
                 'auto_native_output': lambda s: saves.append(s['game'])}
        with mock.patch.dict(run.__dict__, fakes):
            run.select_game_for_folder(settings, "folder")
        return current[0], settings['game'], saves

    def test_other_game_is_selected_and_the_saved_choice_is_kept(self):
        self.assertEqual(self.select('CUSA00575', 'second_son'), ('first_light', 'first_light', ['second_son']))
        self.assertEqual(self.select('CUSA00004', 'first_light'), ('second_son', 'second_son', ['first_light']))

    def test_same_or_unknown_game_changes_nothing(self):
        self.assertEqual(self.select('CUSA00223', 'second_son'), ('second_son', 'second_son', []))
        self.assertEqual(self.select(None, 'first_light'), ('first_light', 'first_light', []))


class Manifest(unittest.TestCase):
    def test_settings_match_the_launcher(self):
        manifest = json.loads((PORT / "packaging" / "recomplauncher.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["start"]["args"], ["--play", "--game", "{game}"])
        for item in manifest["settings"]:
            for key, value in item["defaults"].items():
                self.assertIn(key, run.DEFAULT_SETTINGS)
                self.assertIs(type(json.loads(value)), type(run.DEFAULT_SETTINGS[key]))
        window = next(item for item in manifest["settings"] if item["id"] == "window")
        self.assertEqual([json.loads(c["set"]["display_mode"]) for c in window["choices"]], ["Windowed", "Borderless"])
        self.assertEqual(json.loads(window["defaults"]["display_mode"]), "Borderless")
        for script in ("windows", "linux"):
            self.assertIn("packaging/recomplauncher.json",
                          (PORT / "packaging" / script / "package.sh").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
