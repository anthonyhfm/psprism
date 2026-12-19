"""Exercise the 3DS measurement tools with synthetic inputs only."""

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))

import ge_call_reuse as ge
import measure_n3ds
import run_azahar


class BenchTools(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_completed_frames_and_partial_passes(self):
        log = self.root / 'frames.log'
        log.write_text(
            '[psprism:frames] frame=420 frames=30 renders=1 passes=2 span_ms=8000 max_ms=2000\n'
            '[psprism:frames] frame=450 frames=30 renders=29 passes=57 span_ms=1000 max_ms=39\n'
            '[psprism:frames] frame=480 frames=30 renders=31 passes=60 span_ms=2000 max_ms=72\n')
        result = measure_n3ds.summarize(log, 420, 480)
        self.assertEqual((result['frames'], result['renders'], result['passes']), (60, 60, 117))
        self.assertEqual(result['guest_fps'], 20)
        self.assertEqual(result['render_fps'], 20)
        self.assertEqual(result['min_window_fps'], 15)
        self.assertEqual(result['max_ms'], 72)
        for start, end in [(421, 480), (420, 510), (450, 450)]:
            with self.assertRaises(ValueError):
                measure_n3ds.summarize(log, start, end)

    def test_live_child_can_invalidate_an_unchanged_parent(self):
        def commands(value):
            return [(1, 0x100, ge.CALL << 24), (1, 0x200, ge.CALL << 24),
                    (1, 0x300, value), (1, 0x304, ge.RET << 24),
                    (1, 0x204, ge.RET << 24), (1, 0x104, ge.END << 24)]

        calls, discarded = ge.identify_calls(commands(1) + commands(2))
        self.assertEqual((len(calls), discarded), (4, 0))
        first, second = calls[1].fingerprints(), calls[3].fingerprints()
        self.assertEqual(first[0], second[0])
        self.assertNotEqual(first[1], second[1])
        self.assertEqual(ge.identify_calls(commands(1)[:4]), ([], 2))
        trace = self.root / 'short.pgtr'
        trace.write_bytes(b'PGTR')
        with self.assertRaises(ValueError):
            ge.read_trace(trace)

    def test_separate_azahar_profile(self):
        normal = self.root / 'normal.ini'
        original = ('[Core]\ncpu_clock_percentage=100\n[Controls]\nbutton_A=custom\n'
                    '[UI]\nPaths\\language=en\n[Other]\nkey=private\n')
        normal.write_text(original)
        profile = self.root / 'standalone'
        file = profile / 'config' / 'azahar-emu' / 'qt-config.ini'
        for clock in (300, 100):
            run_azahar.prepare(profile, run_azahar.settings(normal), self.root / 'sd', clock)
            settings = run_azahar.settings(file)
            self.assertEqual(settings.getint('Core', 'cpu_clock_percentage'), clock)
            self.assertEqual(settings.getint('Renderer', 'frame_limit'), 100)
            self.assertTrue(settings.getboolean('System', 'is_new_3ds'))
            self.assertEqual(settings['Controls']['button_A'], 'custom')
            self.assertEqual(settings['UI'][r'Paths\language'], 'en')
            self.assertEqual(Path(settings['Data%20Storage']['sdmc_directory']), self.root / 'sd')
            self.assertNotIn('Other', settings)
            self.assertEqual(normal.read_text(), original)


if __name__ == '__main__':
    unittest.main()
