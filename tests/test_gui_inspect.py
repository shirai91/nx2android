"""Inspection diagnostics through real Qt processes; no game files or devices."""
import json, os, sys, tempfile, time, unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
try:
    from PySide6.QtCore import QEvent, QEventLoop, QObject, QProcess, QTimer
    from PySide6.QtGui import QTextDocument
    from PySide6.QtWidgets import QApplication
except ImportError:
    QApplication = None
if QApplication is not None:
    from gui import runner
    from gui.app import PortTab


@unittest.skipIf(QApplication is None, 'PySide6 is needed for the GUI tests')
class InspectionProcesses(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def setUp(self):
        self.folder = tempfile.TemporaryDirectory(prefix='nx2a_gui_test_')
        self.addCleanup(self.folder.cleanup)
        # Construction normally refreshes adb devices; inspection needs none.
        with patch.object(PortTab, 'refresh_devices'):
            self.tab = PortTab(None)
        self.addCleanup(self.tab.deleteLater)
        self.tab.folder.setText(self.folder.name)

    def run_child(self, script, *, inspect=True, failed=False, missing=False):
        """Run the actual callbacks and wait for their deferred process cleanup."""
        loop, owner = QEventLoop(), self.tab if inspect else QObject()
        replies, errors, destroyed, processes = [], [], [], []
        def child(parent, args):
            p = QProcess(parent)
            p.setProgram(str(Path(self.folder.name) / 'missing-executable') if missing else sys.executable)
            p.setArguments(['-c', script])
            p.destroyed.connect(lambda: destroyed.append(True))
            p.destroyed.connect(loop.quit)
            processes.append(p)
            return p
        timer = QTimer(); timer.setSingleShot(True); timer.timeout.connect(loop.quit)
        with patch.object(runner, '_porter', child):
            if inspect:
                self.tab.inspect()
            else:
                options = {'failed': lambda message, code: errors.append((message, code))} if failed else {}
                runner.call_json(owner, ['synthetic'], lambda obj, code: replies.append((obj, code)), **options)
            timer.start(3000); loop.exec(); timer.stop()
        cleaned_up = bool(destroyed)
        if not cleaned_up:
            for p in processes:
                if p.state() != QProcess.NotRunning: p.kill(); p.waitForFinished(1000)
                p.deleteLater()
            self.app.sendPostedEvents(None, QEvent.DeferredDelete)
        return replies, errors, cleaned_up

    def card_text(self):
        doc = QTextDocument(); doc.setHtml(self.tab.card.text())
        return doc.toPlainText()

    def test_stderr_failure_reaches_inspection_card_as_literal_text(self):
        diagnostic = 'ImportError: synthetic <dependency> & details\nsecond line'
        _, _, cleaned = self.run_child(f'import sys; sys.stderr.write({diagnostic!r}); sys.exit(7)')
        text = self.card_text()
        self.assertIn('ImportError: synthetic <dependency> & details', text)
        self.assertIn('second line', text)
        self.assertNotIn('No game found', text)
        self.assertFalse(self.tab.port_btn.isEnabled())
        self.assertIsNone(self.tab.info)
        self.assertTrue(cleaned)

    def test_invalid_or_empty_output_reports_process_failure(self):
        for script in ('print("not JSON")', 'pass', 'import sys; sys.exit(9)'):
            with self.subTest(script=script):
                _, _, cleaned = self.run_child(script)
                self.assertNotIn('No game found', self.card_text())
                self.assertIn('inspect', self.card_text().lower())
                self.assertTrue(cleaned)

    def test_failed_launch_finishes_inspection_and_cleans_up(self):
        _, _, cleaned = self.run_child('', missing=True)
        self.assertNotIn('Reading the game folder', self.card_text())
        self.assertIn('start', self.card_text().lower())
        self.assertIsNone(self.tab.info)
        self.assertTrue(cleaned)

    def test_structured_error_is_preserved_and_escaped(self):
        diagnostic = 'Cannot read <synthetic> & another file'
        result = json.dumps({'error': diagnostic})
        _, _, cleaned = self.run_child(f'import sys; print({result!r}); sys.stderr.write("ignored warning"); sys.exit(2)')
        self.assertEqual(self.card_text(), diagnostic)
        self.assertIsNone(self.tab.info)
        self.assertTrue(cleaned)

    def test_unsupported_result_with_exit_two_remains_inspectable(self):
        info = {'title_id': '0100000000AAA000', 'name': 'Synthetic title', 'android': None, 'profile': False,
                'supported': False, 'experimental': True, 'updates': [], 'dlc': [], 'reason': 'No Android profile'}
        result = json.dumps(info)
        _, _, cleaned = self.run_child(f'import sys; print({result!r}); sys.stderr.write("ignored warning"); sys.exit(2)')
        self.assertEqual(self.tab.info, info)
        self.assertIn('Synthetic title', self.card_text())
        self.assertFalse(self.tab.port_btn.isEnabled())
        self.tab.experimental.setChecked(True)
        self.assertTrue(self.tab.port_btn.isEnabled())
        self.assertTrue(cleaned)

    def test_list_callers_keep_list_and_none_results(self):
        for script, want in [('print("[]")', ([], 0)), ('import sys; sys.stderr.write("failure"); sys.exit(3)', (None, 3))]:
            with self.subTest(script=script):
                replies, errors, cleaned = self.run_child(script, inspect=False)
                self.assertEqual(replies, [want])
                self.assertEqual(errors, [])
                self.assertTrue(cleaned)

    def test_optional_failure_callback_does_not_replace_valid_json(self):
        for result in ('[]', '{"error": "structured failure"}', '{"supported": false}'):
            with self.subTest(result=result):
                replies, errors, cleaned = self.run_child(f'import sys; print({result!r}); sys.exit(2)', inspect=False, failed=True)
                self.assertEqual(replies, [(json.loads(result), 2)])
                self.assertEqual(errors, [])
                self.assertTrue(cleaned)

    def test_failed_launch_calls_legacy_callback_once(self):
        replies, errors, cleaned = self.run_child('', inspect=False, missing=True)
        self.assertEqual(len(replies), 1)
        self.assertIsNone(replies[0][0])
        self.assertNotEqual(replies[0][1], 0)
        self.assertEqual(errors, [])
        self.assertTrue(cleaned)

    @unittest.skipIf(os.name == 'nt', 'POSIX signal exit')
    def test_crashed_process_calls_failure_callback_once(self):
        script = 'import os, signal, sys; sys.stderr.write("synthetic crash\\n"); sys.stderr.flush(); os.kill(os.getpid(), signal.SIGKILL)'
        replies, errors, cleaned = self.run_child(script, inspect=False, failed=True)
        self.assertEqual(replies, [])
        self.assertEqual(len(errors), 1)
        self.assertIn('synthetic crash', errors[0][0])
        self.assertNotEqual(errors[0][1], 0)
        self.assertTrue(cleaned)


@unittest.skipIf(QApplication is None, 'PySide6 is needed for the GUI tests')
class PortTabState(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def setUp(self):
        with patch.object(PortTab, 'refresh_devices'):
            self.tab = PortTab(None)
        self.addCleanup(self.tab.deleteLater)

    def test_a_late_answer_for_an_earlier_folder_is_ignored(self):
        asked = []
        info = lambda name, ok: dict(title_id='0100000000000000', name=name, supported=ok, updates=[], dlc=[])
        with tempfile.TemporaryDirectory(prefix='nx2a_gui_test_') as a, tempfile.TemporaryDirectory(prefix='nx2a_gui_test_') as b, \
             patch('gui.app.call_json', side_effect=lambda parent, args, done, failed: asked.append((done, failed))):
            self.tab.folder.setText(a); self.tab.inspect(); self.tab.folder.setText(b); self.tab.inspect()
            asked[-1][0](info('Second', True), 0)
            asked[0][0](info('First', False), 0); asked[0][1]('late failure', 1)
            self.assertEqual(self.tab.info['name'], 'Second'); self.assertIn('Second', self.tab.card.text()); self.assertTrue(self.tab.port_btn.isEnabled())
            self.tab.folder.setText(''); self.tab.inspect(); asked[-1][0](info('Second', True), 0)
            self.assertIsNone(self.tab.info); self.assertFalse(self.tab.port_btn.isEnabled())   # no folder: nothing to port

    def test_an_install_keeps_the_last_port(self):   # porter install sends no result: the two buttons stay for the port it installed
        res = {'ev': 'result', 'apk': '/out/a.apk', 'data': '/out/a-data'}; started = []
        with patch.object(self.tab.porter, 'start', side_effect=started.append):
            self.tab.run(['port', '/games/x']); self.tab.on_event(res); self.tab.on_finished(0)
            for code in (0, 1):
                self.tab.install_now()
                self.assertFalse(self.tab.inst_btn.isEnabled())
                self.tab.on_finished(code)
                self.assertTrue(self.tab.inst_btn.isEnabled()); self.assertTrue(self.tab.open_btn.isEnabled()); self.assertEqual(self.tab.result, res)
            self.assertEqual([a[0] for a in started], ['port', 'install', 'install'])
            self.tab.run(['port', '/games/y']); self.tab.on_finished(1)   # a new port drops it
            self.assertIsNone(self.tab.result); self.assertFalse(self.tab.inst_btn.isEnabled())

    @unittest.skipIf(os.name == 'nt', 'POSIX process groups')
    def test_stop_ends_the_children_too(self):   # what the window's closeEvent calls
        def alive(pid):
            try: os.kill(pid, 0); return True
            except ProcessLookupError: return False
        script = 'import subprocess, sys; c = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"]); print(c.pid, flush=True); c.wait()'
        real = runner._porter
        def child(parent, args):
            p = real(parent, args); p.setArguments(['-c', script]); return p
        porter, said, loop = runner.Porter(self.tab), [], QEventLoop()
        porter.event.connect(lambda ev: (said.append(ev), loop.quit())); QTimer.singleShot(10000, loop.quit)
        with patch.object(runner, '_porter', child): porter.start([])
        loop.exec()
        pid = int(said[0] if not isinstance(said[0], dict) else said[0]['msg']); self.assertTrue(alive(pid))
        porter.stop(); self.assertFalse(porter.running())
        for _ in range(100):
            if not alive(pid): break
            time.sleep(0.05)
        self.assertFalse(alive(pid))
        porter.stop()   # nothing runs: no error

    def test_closing_the_window_stops_both_commands(self):
        from gui.app import Window
        with patch('gui.app.call_json'), patch.object(PortTab, 'refresh_devices'): w = Window()
        self.addCleanup(w.deleteLater)
        with patch.object(w.port.porter, 'stop') as port, patch.object(w.setup.fetch, 'stop') as fetch: w.close()
        port.assert_called_once(); fetch.assert_called_once()


@unittest.skipIf(QApplication is None, 'PySide6 is needed for the GUI tests')
class SdCardWarning(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def test_shown_only_while_the_sd_box_is_on(self):
        with patch.object(PortTab, 'refresh_devices'):
            tab = PortTab(None)
        self.addCleanup(tab.deleteLater)
        self.assertTrue(tab.romfs_sd_warn.isHidden())
        tab.romfs_sd.setChecked(True)
        self.assertFalse(tab.romfs_sd_warn.isHidden())
        self.assertEqual(tab.romfs_args(), ['--romfs-at', 'sd'])
        tab.romfs_sd.setChecked(False)
        self.assertTrue(tab.romfs_sd_warn.isHidden())


@unittest.skipIf(QApplication is None, 'PySide6 is needed for the GUI tests')
class ModsAndAspect(unittest.TestCase):   # the Mods field (porter port --mod, once each) and Picture aspect (--aspect)
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def args(self, mods, aspect=None, typed=None):
        with patch.object(PortTab, 'refresh_devices'):
            tab = PortTab(None)
        self.addCleanup(tab.deleteLater)
        tab.folder.setText('/games/x'); tab.mods.setText(mods)
        if aspect is not None: tab.aspect.setCurrentIndex(tab.aspect.findData(aspect))
        if typed is not None: tab.aspect.setEditText(typed)
        got = []
        with patch('gui.app.config.load', return_value={'keys': '/k'}), patch.object(tab, 'run', side_effect=got.append): tab.start()
        return got[0]

    def test_each_mod_and_the_aspect_become_arguments(self):
        a = self.args(' /mods/a.zip | /my mods/b folder |  ', '21:9')
        self.assertEqual([a[i + 1] for i, x in enumerate(a) if x == '--mod'], ['/mods/a.zip', '/my mods/b folder'])
        self.assertEqual(a[a.index('--aspect') + 1], '21:9')
        a = self.args('')
        self.assertNotIn('--mod', a); self.assertNotIn('--aspect', a)   # the game's own aspect: nothing passed
        a = self.args('', typed='2.4:1')
        self.assertEqual(a[a.index('--aspect') + 1], '2.4:1')


if __name__ == '__main__': unittest.main()


@unittest.skipIf(QApplication is None, 'PySide6 is needed for the GUI tests')
class PortDefaults(unittest.TestCase):   # the port options start as the configuration says (porter.local.json over config.json), and the tab overrides them
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def tab(self, cfg):
        with patch.object(PortTab, 'refresh_devices'), patch('gui.app.config.load', return_value=cfg):
            tab = PortTab(None)
        self.addCleanup(tab.deleteLater); tab.folder.setText('/games/x')
        return tab

    def args(self, tab, cfg):
        got = []
        with patch('gui.app.config.load', return_value=cfg), patch.object(tab, 'run', side_effect=got.append): tab.start()
        return got[0]

    def test_defaults_shown_and_passed(self):
        cfg = {'keys': '/k', 'language': 'de', 'vulkan_driver': '/d/libvulkan_freedreno.so', 'menu_button': 'off', 'settings': 'labels=1 rumble=0'}
        tab = self.tab(cfg)
        self.assertEqual((tab.language.currentData(), tab.driver.text(), tab.no_menu_button.isChecked(), tab.pause_settings.text()),
                         ('de', '/d/libvulkan_freedreno.so', True, 'labels=1 rumble=0'))
        a = self.args(tab, cfg)
        self.assertNotIn('--language', a)   # the configured language is porter's to take (English for a game without it)
        self.assertEqual((a[a.index('--vulkan-driver') + 1], a[a.index('--settings') + 1]), ('/d/libvulkan_freedreno.so', 'labels=1 rumble=0'))
        tab.language.setCurrentIndex(tab.language.findData('fr')); a = self.args(tab, cfg)
        self.assertEqual(a[a.index('--language') + 1], 'fr')
        self.assertIn('--no-menu-button', a)

    def test_tab_overrides_the_defaults(self):
        cfg = {'keys': '/k', 'language': 'de', 'vulkan_driver': '/d/x.so', 'menu_button': 'off', 'settings': 'labels=1'}
        tab = self.tab(cfg)
        tab.language.setCurrentIndex(tab.language.findData('')); tab.driver.clear(); tab.no_menu_button.setChecked(False); tab.pause_settings.clear()
        a = self.args(tab, cfg)
        self.assertEqual((a[a.index('--language') + 1], a[a.index('--vulkan-driver') + 1], a[a.index('--settings') + 1]), ('en', 'system', ''))
        self.assertIn('--menu-button', a); self.assertNotIn('--no-menu-button', a)

    def test_a_language_as_porter_takes_it(self):   # a name, a locale tag, any case: the box shows it, and nothing is passed over it
        for given, data in (('German', 'de'), ('de-DE', 'de'), ('zh-cn', 'zh-Hans'), ('SYSTEM', 'system'), ('en-US', ''), ('English', ''), ('Klingon', 'Klingon')):
            cfg = {'keys': '/k', 'language': given}; tab = self.tab(cfg)
            self.assertEqual(tab.language.currentData(), data, given); self.assertNotIn('--language', self.args(tab, cfg), given)
            tab.language.setCurrentIndex(tab.language.findData('ja')); a = self.args(tab, cfg); self.assertEqual(a[a.index('--language') + 1], 'ja')
        tab.language.setCurrentIndex(tab.language.findData('')); a = self.args(tab, cfg); self.assertEqual(a[a.index('--language') + 1], 'en')

    def test_no_configuration_no_extra_arguments(self):
        a = self.args(self.tab({'keys': '/k'}), {'keys': '/k'})
        for x in ('--language', '--vulkan-driver', '--menu-button', '--no-menu-button'): self.assertNotIn(x, a)
        self.assertEqual(a[a.index('--settings') + 1], '')
