from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

import csrc

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / 'nxnative/dm/host'
COMPAT = ROOT / 'nxnative/dm/android/compat'

AAUDIO_H = '''#pragma once
#include <stdint.h>
typedef int32_t aaudio_result_t, aaudio_stream_state_t, aaudio_data_callback_result_t;
typedef struct AAudioStreamStruct AAudioStream; typedef struct AAudioStreamBuilderStruct AAudioStreamBuilder;
typedef aaudio_data_callback_result_t (*AAudioStream_dataCallback)(AAudioStream *, void *, void *, int32_t);
enum { AAUDIO_OK = 0, AAUDIO_ERROR_DISCONNECTED = -899, AAUDIO_CALLBACK_RESULT_CONTINUE = 0, AAUDIO_CALLBACK_RESULT_STOP = 1,
       AAUDIO_STREAM_STATE_UNKNOWN = 1, AAUDIO_STREAM_STATE_OPEN = 2, AAUDIO_STREAM_STATE_STARTED = 4, AAUDIO_STREAM_STATE_STOPPED = 10,
       AAUDIO_STREAM_STATE_CLOSED = 12, AAUDIO_STREAM_STATE_DISCONNECTED = 13 };
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **);
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *, AAudioStream_dataCallback, void *);
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *, AAudioStream **);
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *);
aaudio_result_t AAudioStream_requestStart(AAudioStream *);
aaudio_result_t AAudioStream_requestStop(AAudioStream *);
aaudio_result_t AAudioStream_close(AAudioStream *);
aaudio_stream_state_t AAudioStream_getState(AAudioStream *);
aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *, aaudio_stream_state_t, aaudio_stream_state_t *, int64_t);
int32_t AAudioStream_getDeviceId(AAudioStream *);
const char *AAudio_convertResultToText(aaudio_result_t);
#define AAudioStreamBuilder_setDirection(b, v) ((void)0)
#define AAudioStreamBuilder_setDeviceId(b, v) ((void)0)
#define AAudioStreamBuilder_setSampleRate(b, v) ((void)0)
#define AAudioStreamBuilder_setChannelCount(b, v) ((void)0)
#define AAudioStreamBuilder_setFormat(b, v) ((void)0)
#define AAudioStreamBuilder_setPerformanceMode(b, v) ((void)0)
#define AAudioStreamBuilder_setSharingMode(b, v) ((void)0)
#define AAudioStreamBuilder_setUsage(b, v) ((void)0)
#define AAudioStreamBuilder_setContentType(b, v) ((void)0)
#define AAudioStreamBuilder_setFramesPerDataCallback(b, v) ((void)0)
#define AAudioStreamBuilder_setErrorCallback(b, f, u) ((void)(f))
'''
LOG_H = '#pragma once\n#define __android_log_print(...) ((void)0)\n'


@unittest.skipUnless(sys.platform == 'darwin' and shutil.which('cc'), 'hle_audio.c builds on macOS only (dispatch, TargetConditionals)')
class AudioSharedPathTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix='nx2a-audio-shared-')
        cls.addClassCleanup(temp.cleanup)
        work = Path(temp.name)
        for name, text in (('game_profile.h', ''), ('aaudio/AAudio.h', AAUDIO_H), ('android/log.h', LOG_H)):
            (work / name).parent.mkdir(exist_ok=True)
            (work / name).write_text(text, encoding='utf-8')
        # only the AudioToolbox subset: the compat folder's other headers replace what macOS has itself
        shutil.copytree(COMPAT / 'include/AudioToolbox', work / 'AudioToolbox')
        unit = csrc.read('nxnative/dm/android/compat/audiotoolbox_aaudio.c')
        asm = csrc.between(unit, '__asm__(', '\n', 'the big-stack entry')
        hold = csrc.between(unit, 'HOLD_MAX_S = ', ' }', 'the hold time')
        (work / 'unit.c').write_text(unit.replace(asm, '').replace(hold, 'HOLD_MAX_S = 1'), encoding='utf-8')
        cls.binary = work / 'audio_shared_path'
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g', '-D__ANDROID__', '-DAUDIO_UNIT_C="unit.c"',
                        '-I', str(work), '-I', str(COMPAT), '-I', str(ROOT / 'nxnative/dm/android'), '-I', str(HOST),
                        str(ROOT / 'tests/audio_shared_path.c'), '-o', str(cls.binary)], check=True, timeout=60)

    def run_fixture(self, scenario):
        r = subprocess.run([str(self.binary), scenario], capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_a_stuck_endpoint_is_replaced(self):
        self.run_fixture('stuck')

    def test_a_stopped_output_does_not_keep_a_stuck_endpoint(self):
        self.run_fixture('stuck_beside_stopped')

    def test_one_stalled_output_leaves_the_others_alone(self):
        self.run_fixture('one_stalls')

    def test_a_long_pause_gives_the_endpoint_back(self):
        self.run_fixture('long_pause')
