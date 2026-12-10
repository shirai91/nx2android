"""The Setup tab's saved settings through a real Qt widget; no tools, game files or devices."""
import os, sys, tempfile, unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
try:
    from PySide6.QtWidgets import QApplication
except ImportError:
    QApplication = None
if QApplication is not None:
    from gui.app import SetupTab
from porter import config


@unittest.skipIf(QApplication is None, 'PySide6 is needed for the GUI tests')
class SetupFirmware(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def setUp(self):
        d = tempfile.TemporaryDirectory(prefix='nx2a_gui_setup_'); self.addCleanup(d.cleanup)
        self.cfg = Path(d.name) / 'config.json'
        for p in (patch.object(config, 'path', lambda: self.cfg), patch.object(SetupTab, 'check')):   # check runs porter doctor
            p.start(); self.addCleanup(p.stop)

    def test_firmware_row_sits_below_the_output_folder(self):
        keys = [k for k, _, _ in SetupTab.FIELDS]
        self.assertEqual(keys.index('firmware'), keys.index('out') + 1)
        self.assertEqual(dict((k, kind) for k, _, kind in SetupTab.FIELDS)['firmware'], 'dir')

    def test_saved_firmware_is_the_porter_setting(self):
        config.set_value('firmware', 'C:/old')
        tab = SetupTab(None)
        self.assertEqual(tab.edits['firmware'].text(), 'C:/old')   # load: the saved one
        tab.edits['firmware'].setText('  D:/switch/registered  ')
        tab.save()
        self.assertEqual(config.load()['firmware'], 'D:/switch/registered')   # what porter port reads without --firmware (pipeline.py)


if __name__ == '__main__':
    unittest.main()
