"""Run the export orchestration with a controlled external translator."""
import ast
import collections
import concurrent.futures as cf
import contextlib
import hashlib
import importlib
import io
import json
import os
import re
import shutil
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time
import tracemalloc
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'nxnative/dm/android/tools'
sys.path.insert(0, str(TOOLS))
import dmsv


def reflection(key='0000000000000001', stage='cs'):
    return dict(key=key, stage=stage, cbufs=[], sbufs=[], textures=[], images=[])


def module(stage):
    model = 5 if stage == 'cs' else 0
    w = [0x07230203, 0x10300, 0, 6, 0,
         2 << 16 | 17, 1, 3 << 16 | 14, 0, 1,
         5 << 16 | 15, model, 4, 0x6e69616d, 0,
         6 << 16 | 16, 4, 17, 1, 1, 1,
         2 << 16 | 19, 1, 3 << 16 | 33, 2, 1,
         5 << 16 | 54, 1, 4, 0, 2, 2 << 16 | 248, 5,
         1 << 16 | 253, 1 << 16 | 56]
    return struct.pack(f'<{len(w)}I', *w)


def vertex_module(numeric='float', width=32, channels=4, location=11, component=0, id_offset=0, array_length=None):
    def ident(n): return n + id_offset
    i = ident
    scalar = (22, [i(1), width]) if numeric == 'float' else (21, [i(1), width, numeric == 'sint'])
    array = [] if array_length is None else [(21, [i(9), 32, 0]), (43, [i(9), i(10), array_length]), (28, [i(11), i(2), i(10)])]
    instructions = [(17, [1]), (14, [0, 1]), (15, [0, i(7), 0x6e69616d, 0, i(4)]),
                    *([] if location is None else [(71, [i(4), 30, location])]), (71, [i(4), 31, component]), scalar,
                    (23, [i(2), i(1), channels]), *array, (32, [i(3), 1, i(2) if array_length is None else i(11)]), (59, [i(3), i(4), 1]),
                    (19, [i(5)]), (33, [i(6), i(5)]), (54, [i(5), i(7), 0, i(6)]),
                    (248, [i(8)]), (253, []), (56, [])]
    words = [0x07230203, 0x10300, 0, i(9 if array_length is None else 12), 0]
    for op, args in instructions: words.extend([(len(args)+1)<<16|op, *args])
    return struct.pack(f'<{len(words)}I', *words)


class ExportChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='nx2a_export_check_'); self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name); self.out = self.root / 'out.dmsv'; self.out.write_bytes(b'previous bundle')
        self.report = self.root / 'report.json'; self.stage = 'cs'; self.calls = 0
        self.behavior = 'ok'; self.reflect = True; self.second_shader = False; self.bad_resource = None
        self.jobs = 1; self.bad_key = None; self.log = io.StringIO(); self.bindings = []
        self.job_history = []; self.inference = {'0': 'uint'}
        self.shader_count = 0; self.extra_spv = b''; self.spv_override = None
        self.zstd = 0
        self.fetch1d = 'off'
        (self.root / 'pkg').mkdir()

    def translate(self, argv, **kwargs):
        self.calls += 1; jobs = json.loads(Path(argv[2]).read_text()); dest = Path(argv[3])
        self.job_history.extend(jobs)
        affected = self.bad_key is None or any(job['key'] == self.bad_key for job in jobs)
        if affected and self.behavior == 'launch-failed': raise OSError('translator unavailable')
        if affected and any(job.get('constant_buffer_address') is True for job in jobs):
            if self.behavior == 'optimized-launch-failed': raise OSError('optimizer unavailable')
            if self.behavior == 'optimized-process-failed':
                return subprocess.CompletedProcess(argv, 17, '', 'injected optimizer failure\nsecond error line')
        bad = 0
        for job in jobs:
            broken = self.bad_key is None or job['key'] == self.bad_key
            if self.behavior == 'partial' and job['key'].endswith('2'): bad += 1; continue
            if broken and self.behavior in ('process-failed', 'crash-after-output'): bad += 1; continue
            if broken and self.behavior == 'second-missing' and job['attr']: bad += 1; continue
            optimized = job.get('constant_buffer_address') is True
            if broken and self.behavior == 'optimized-missing' and optimized: bad += 1; continue
            key = job['key']
            spv = vertex_module(id_offset=20 if optimized else 0) if self.stage == 'vs' else module(self.stage)
            if self.stage == 'vs' and not optimized and job['tex'].get('7') == 'buffer': spv = vertex_module(id_offset=10)
            if self.behavior == 'input-type-change': spv = vertex_module('sint' if optimized else 'float')
            if broken and (self.behavior == 'baseline-interface-unsupported' or
                           self.behavior == 'optimized-interface-unsupported' and optimized): spv = vertex_module(location=None)
            if broken and optimized and self.behavior == 'optimized-bad-module': spv = b'bad module'
            (dest / f'{key}.spv').write_bytes(b'bad module' if broken and self.behavior == 'bad-module' else self.spv_override or spv + self.extra_spv)
            if broken and self.behavior == 'failed-after-spv': bad += 1; continue
            if broken and optimized and self.behavior == 'optimized-missing-reflection': bad += 1; continue
            resource = reflection(key, self.stage)
            if self.fetch1d == 'buffer':
                resource['fetch1d'] = [7]
                if job['tex'].get('7') == 'buffer': resource['cbufs'] = [dict(binding=0, slot=3)]
            if self.behavior != 'old-translator': resource['constant_buffer_address'] = job.get('constant_buffer_address', True)
            if broken and optimized and self.behavior == 'optimized-no-ack': resource.pop('constant_buffer_address')
            if broken and optimized and self.behavior == 'optimized-bad-reflection': resource['key'] = 'wrong'
            if self.behavior == 'optimized-binding-mismatch':
                resource['sbufs'] = [dict(binding=4 if broken and optimized else 3, slot=0, cb_slot=0, cb_offset=132, flags=1)]
            if self.reflect or not broken: (dest / f'{key}.res.json').write_text(json.dumps(self.bad_resource if broken and self.bad_resource is not None else resource))
        summary = f'translated: {len(jobs)-bad} ok, {bad} failed\n'
        if affected and self.behavior in ('process-failed', 'crash-after-output'):
            return subprocess.CompletedProcess(argv, 17, '', 'injected translator failure')
        return subprocess.CompletedProcess(argv, 1 if bad else 0, summary, '')

    def run_export(self):
        table = self.root / 'shader_map.tsv'
        count = self.shader_count or (2 if self.second_shader else 1)
        table.write_text(''.join(f'{self.stage}_test.bin\t0\t0\t{k:016x}\t0\n' for k in range(1, count + 1)))
        (self.root / 'pkg' / f'{self.stage}_test.bin').write_bytes(b'fixture')
        game = SimpleNamespace(table=lambda name: self.root / name, get=lambda k, d=None: self.fetch1d if k == 'android_fetch1d' else d)
        try: products = importlib.import_module('shader_products')
        except ModuleNotFoundError: products = None
        numeric = {}
        for name in ('spv_half', 'spv_precise', 'spv_texture_offsets'):
            try: numeric[name] = importlib.import_module(name)
            except ModuleNotFoundError: numeric[name] = None
        env = dict(**numeric, collections=collections, cf=cf, os=os, json=json, struct=struct,
                   tempfile=tempfile, subprocess=subprocess, dmsv=dmsv, Path=Path, re=re, time=time,
                   shader_products=products, GAME=game, MAP=str(table), XLATE_DLL='translator.dll',
                   XLATE_ENV=dict(os.environ, DM_SHADER_CBUF_BOUNDS='0'),
                   spirv_patches=lambda: {}, DEMOTE=False, spv_post=None,   # no profile rule for the translated SPIR-V (tests/test_spv_post.py has those)
                   a=SimpleNamespace(pkg=str(self.root/'pkg'), out=str(self.out), capture=None, keys='',
                                     jobs=self.jobs, dotnet='dotnet', zstd=self.zstd, report=str(self.report), spirv_tools=None),
                   STAGES={'vs': 0, 'cs': 5}, kinds_all=collections.Counter(),
                   captured=lambda _: {}, records=lambda _: [b'fixture'],
                   job_for=lambda key, stage, rec, w: ({'key': key, 'attr': {}, 'tex': {}}, b''),
                   int_inputs=lambda _: self.inference,
                   spirv_bindings=lambda _: (self.bindings, [1, 1, 1], {1: [0, 0, 0], 3: [0, 0, 0]}),
                   refl_bin=lambda cl,c1,hdr: struct.pack('<5I', 0, 0, *hdr),
                   classify=lambda *args: dict(kind='ssbo'),
                   fork_map=lambda fn, items, J, init=None: [fn(i) for i in items])
        source = TOOLS / 'shader_vk.py'; tree = ast.parse(source.read_text(encoding='utf-8'))
        nodes = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in ('main', 'remap_handles', 'final_map', '_final_one', '_final_init', '_use_baseline')]
        exec(compile(ast.Module(body=nodes, type_ignores=[]), str(source), 'exec'), env)
        with mock.patch.dict(os.environ, {'WORK': str(self.root)}), mock.patch.object(subprocess, 'run', side_effect=self.translate), contextlib.redirect_stdout(self.log):
            env['main']()

    @unittest.skipUnless(shutil.which('spirv-as') and shutil.which('spirv-val'), 'requires NDK SPIR-V tools on PATH')
    def test_exact_offsets_reach_published_bundle(self):
        from test_shader_exact_offsets import ASSEMBLY
        raw=subprocess.check_output(['spirv-as','--target-env','spv1.3','-o','-','-'],input=ASSEMBLY.encode())
        with mock.patch(__name__ + '.module', return_value=raw): self.run_export()
        with dmsv.Bundle(self.out) as bundle: exported=bytes(bundle.spv(bundle.entries[0]))
        result=subprocess.run(['spirv-val','--target-env','vulkan1.1','-'],input=exported,capture_output=True)
        self.assertEqual(result.returncode,0,result.stderr.decode())

    def test_numeric_failure_omits_only_affected_shader(self):
        self.second_shader = True
        with mock.patch.object(importlib.import_module('spv_half'), 'lower', side_effect=[ValueError('unsupported half-pack signature'), module('cs')]):
            self.run_export()
        with dmsv.Bundle(self.out) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], [2])
        report = json.loads(self.report.read_text())
        self.assertEqual(report['failed'], [['0000000000000001', 'unsupported half-pack signature']])

    @unittest.skipUnless(shutil.which('glslc'), 'requires NDK glslc on PATH')
    def test_numeric_passes_reach_published_bundle(self):
        source = b"""#version 450
layout(local_size_x=1) in;
layout(set=0,binding=0,std430) buffer Data {vec2 a; float smallest; uint packed;} d;
void main(){d.smallest=min(d.a.x,d.a.y);d.packed=packHalf2x16(d.a);}
"""
        raw = subprocess.check_output(['glslc', '-fshader-stage=compute', '--target-env=vulkan1.1', '-', '-o', '-'], input=source)
        with mock.patch(__name__ + '.module', return_value=raw): self.run_export()
        with dmsv.Bundle(self.out) as bundle: exported = bytes(bundle.spv(bundle.entries[0]))
        def operations(data):
            w=struct.unpack('<'+'I'*(len(data)//4),data); at=5; ops=[]
            while at<len(w):
                if w[at]&0xffff==12: ops.append(w[at+4])
                at+=w[at]>>16
            return ops
        self.assertIn(37,operations(raw)); self.assertIn(58,operations(raw))
        self.assertNotIn(37,operations(exported)); self.assertNotIn(58,operations(exported))
        self.assertIn(79,operations(exported))

    def test_normal_per_shader_failure_keeps_best_effort_export(self):
        self.behavior = 'partial'; self.second_shader = True
        self.run_export()
        report = json.loads(self.report.read_text())
        self.assertEqual(report['expected'], [['0000000000000001',5], ['0000000000000002',5]])
        self.assertEqual(report['failed'], [['0000000000000002','no output']])
        with dmsv.Bundle(str(self.out)) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], [1])

    def assert_failed(self, key, reason, emitted):
        report = json.loads(self.report.read_text())
        self.assertEqual([row[0] for row in report['failed']], [key])
        self.assertIn(reason, report['failed'][0][1])
        self.assertIn('[RED] ' + key, self.log.getvalue())
        with dmsv.Bundle(str(self.out)) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], emitted)

    def test_failed_translator_batch_does_not_stop_other_batches(self):
        self.second_shader = True; self.jobs = 2; self.bad_key = '0000000000000002'
        for behavior in ('process-failed', 'launch-failed'):
            with self.subTest(behavior=behavior):
                self.behavior = behavior; self.run_export()
                self.assert_failed(self.bad_key, 'translator', [1])

    def test_crashed_batch_retains_valid_output_from_same_batch(self):
        self.second_shader = True
        self.bad_key = '0000000000000002'
        self.behavior = 'crash-after-output'
        self.run_export()
        self.assert_failed(self.bad_key, 'translator', [1])

    def test_completed_batch_retains_valid_shader_when_failed_shader_left_spirv(self):
        self.second_shader = True
        self.bad_key = '0000000000000002'
        self.behavior = 'failed-after-spv'
        self.run_export()
        self.assert_failed(self.bad_key, 'omitted reflection', [1])

    def test_all_failed_shaders_keep_best_effort_empty_export(self):
        self.behavior = 'process-failed'; self.run_export()
        self.assert_failed('0000000000000001', 'translator', [])

    def test_missing_reflection_omits_only_bad_shader(self):
        self.second_shader = True; self.bad_key = '0000000000000002'; self.reflect = False
        self.run_export(); self.assert_failed(self.bad_key, 'omitted reflection', [1])

    def test_wrong_or_incomplete_reflection_omits_only_bad_shader(self):
        self.second_shader = True; self.bad_key = '0000000000000002'
        for bad in ({}, {**reflection(), 'key': 'wrong'}, {**reflection(self.bad_key), 'stage': 'vs'},
                    {**reflection(self.bad_key), 'sbufs': [{}]}, {**reflection(self.bad_key), 'images': None}):
            with self.subTest(resource=bad):
                self.bad_resource = bad; self.run_export()
                self.assert_failed(self.bad_key, 'reflection', [1])

    def test_malformed_module_omits_only_bad_shader(self):
        self.second_shader = True; self.bad_key = '0000000000000002'; self.behavior = 'bad-module'
        for self.stage in ('cs', 'vs'):
            with self.subTest(stage=self.stage):
                self.run_export(); self.assert_failed(self.bad_key, 'SPIR-V', [1])

    def test_binding_validation_failure_is_reported(self):
        self.bindings = [dict(name='cp_s0', binding=3, type='ssbo')]
        self.run_export(); self.assert_failed('0000000000000001', 'reflection', [])

    def test_second_pass_cannot_reuse_first_pass_shader(self):
        self.stage = 'vs'; self.behavior = 'second-missing'
        self.second_shader = True; self.bad_key = '0000000000000002'
        self.run_export(); self.assert_failed(self.bad_key, 'no output', [1])

    def test_address_pass_runs_after_legacy_inference_with_frozen_attributes(self):
        self.stage = 'vs'; self.run_export()
        self.assertEqual([j['constant_buffer_address'] for j in self.job_history], [False, False, True])
        self.assertEqual([j['attr'] for j in self.job_history], [{}, {'0':'uint'}, {'0':'uint'}])
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])

    def test_inputs_not_inferred_still_get_address_optimization(self):
        self.stage = 'vs'; self.inference = {}; self.run_export()
        self.assertEqual([j['constant_buffer_address'] for j in self.job_history], [False, True])
        self.assertTrue(all(j['attr'] == {} for j in self.job_history))

    def test_fetch1d_retry_precedes_optimization_and_survives_fallback(self):
        self.stage = 'vs'; self.fetch1d = 'buffer'; self.behavior = 'optimized-missing'
        self.run_export()
        self.assertEqual([(j['constant_buffer_address'], j['attr'], j['tex']) for j in self.job_history],
                         [(False, {}, {}), (False, {'0': 'uint'}, {}),
                          (False, {'0': 'uint'}, {'7': 'buffer'}), (True, {'0': 'uint'}, {'7': 'buffer'})])
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])
        with dmsv.Bundle(self.out) as bundle:
            self.assertEqual(bundle.spv(bundle.entries[0]), vertex_module(id_offset=10))
        resource = json.loads(next(self.root.glob('shvk_*/0000000000000001.res.json')).read_text())
        self.assertEqual(resource['cbufs'], [dict(binding=0, slot=3)])
        self.assertIs(resource['constant_buffer_address'], False)

    def test_fetch1d_retry_still_applies_to_compute(self):
        self.fetch1d = 'buffer'; self.run_export()
        self.assertEqual([j['tex'] for j in self.job_history], [{}, {'7': 'buffer'}])
        self.assertFalse(any('constant_buffer_address' in j for j in self.job_history))
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])

    def test_vertex_finalization_keeps_lowered_products_file_backed(self):
        self.stage = 'vs'
        nop = struct.pack('<I', 1 << 16)
        for self.behavior in ('ok', 'optimized-bad-module'):
            with self.subTest(behavior=self.behavior), mock.patch.object(importlib.import_module('spv_precise'), 'lower', side_effect=lambda spv: spv + nop):
                self.run_export()
                raw = vertex_module(id_offset=20 if self.behavior == 'ok' else 0)
                with dmsv.Bundle(self.out) as bundle:
                    self.assertEqual(bundle.spv(bundle.entries[0]), raw + nop)
                translated = sorted(self.root.glob('shvk_*/0000000000000001.spv'), key=lambda p: p.stat().st_mtime_ns)[-1]
                self.assertEqual(translated.read_bytes(), raw)
                self.assertEqual(translated.with_suffix('.bundle.spv').read_bytes(), raw + nop)

    def assert_fallback(self, key, reason, emitted=(1,)):
        self.assertEqual(json.loads(self.report.read_text())['failed'], [])
        lines = [line for line in self.log.getvalue().splitlines() if 'using baseline vertex shader' in line]
        self.assertEqual(len(lines), 1)
        self.assertIn('[RED] ' + key, lines[0])
        self.assertIn(reason, lines[0])
        with dmsv.Bundle(str(self.out)) as bundle:
            self.assertEqual([e[0] for e in bundle.entries], list(emitted))
            entry = next(e for e in bundle.entries if e[0] == int(key, 16))
            baseline = vertex_module(location=None) if self.behavior == 'baseline-interface-unsupported' else vertex_module()
            self.assertEqual(bundle.spv(entry), baseline)
        resource = next(self.root.glob('shvk_*/' + key + '.res.json'))
        self.assertIs(json.loads(resource.read_text())['constant_buffer_address'], False)

    def test_failed_optimized_pass_uses_baseline_product(self):
        self.stage = 'vs'; self.behavior = 'optimized-missing'
        self.second_shader = True; self.bad_key = '0000000000000002'
        self.run_export(); self.assert_fallback(self.bad_key, 'no output', [1, 2])

    def test_changed_optimized_input_type_uses_baseline(self):
        self.stage = 'vs'; self.behavior = 'input-type-change'
        self.run_export(); self.assert_fallback('0000000000000001', 'changed the baseline vertex input interface')

    def test_unreadable_baseline_interface_skips_only_optimization(self):
        self.stage = 'vs'; self.behavior = 'baseline-interface-unsupported'
        self.run_export(); self.assert_fallback('0000000000000001', 'without a supported location')
        self.assertFalse(any(j['constant_buffer_address'] for j in self.job_history))

    def test_invalid_optimized_products_use_baseline(self):
        self.stage = 'vs'
        cases = {'optimized-bad-module': 'SPIR-V', 'optimized-missing-reflection': 'omitted reflection',
                 'optimized-bad-reflection': 'reflection identity', 'optimized-no-ack': 'did not enable',
                 'optimized-interface-unsupported': 'without a supported location',
                 'optimized-launch-failed': 'optimizer unavailable', 'optimized-process-failed': 'injected optimizer failure'}
        for self.behavior, reason in cases.items():
            with self.subTest(behavior=self.behavior):
                self.log = io.StringIO(); self.job_history = []
                self.run_export(); self.assert_fallback('0000000000000001', reason)

    def test_optimized_binding_mismatch_restores_baseline_reflection_too(self):
        self.stage = 'vs'; self.behavior = 'optimized-binding-mismatch'
        self.bindings = [dict(name='vp_s0', binding=3, type='ssbo')]
        self.run_export(); self.assert_fallback('0000000000000001', 'reflection does not match')

    def test_valid_optimized_product_is_packed(self):
        self.stage = 'vs'; self.run_export()
        self.assertNotIn('using baseline vertex shader', self.log.getvalue())
        with dmsv.Bundle(str(self.out)) as bundle:
            self.assertEqual(bundle.spv(bundle.entries[0]), vertex_module(id_offset=20))

    def test_stale_translator_cannot_silently_skip_interface_baseline(self):
        self.stage = 'vs'; self.behavior = 'old-translator'
        self.run_export(); self.assert_failed('0000000000000001', 'did not disable', [])

    def test_export_reports_exact_expected_inventory(self):
        self.run_export()
        self.assertTrue(self.report.is_file())
        report = json.loads(self.report.read_text())
        self.assertEqual(report['expected'], [['0000000000000001', 5]])
        self.assertEqual(report['failed'], [])
        with dmsv.Bundle(str(self.out)) as b:
            self.assertEqual([(x[0], x[1]) for x in b.entries], [(1, 5)])

    def test_translation_reports_its_progress(self):   # a translation of minutes is not a silence: the count grows line by line
        self.run_export()
        lines = self.log.getvalue().splitlines()
        self.assertIn('progress: translating 1 shaders: 0/1 shaders', lines)
        self.assertTrue(any(l.startswith('progress: translating 1 shaders: 1/1 shaders (1 of 1 batches,') for l in lines), lines)
        self.assertTrue(any(l.startswith('translating 1 shaders: 1 batches,') for l in lines), lines)   # the time the pass took

    def test_every_progress_line_means_something_to_the_porter(self):   # the porter reads these lines: a line it cannot read is a lost count
        sys.path.insert(0, str(ROOT))
        from porter.pipeline import shader_progress
        self.shader_count = 2; self.jobs = 2
        self.run_export()
        progress = [l for l in self.log.getvalue().splitlines() if l.startswith('progress:')]
        self.assertTrue(progress, self.log.getvalue())
        for line in progress:
            parsed = shader_progress(line)
            self.assertIsNotNone(parsed, line)
            self.assertEqual(parsed[2], 2, line)   # the count of the shaders of the pass

    @unittest.skipUnless(dmsv.zstd_mod(), 'no zstd in this Python')
    def test_compression_reports_its_progress(self):   # the bundle's SPIR-V is compressed after the translation: that wait is not a silence either
        sys.path.insert(0, str(ROOT))
        from porter.pipeline import shader_progress
        self.shader_count = 2; self.zstd = 3
        self.run_export()
        lines = [l for l in self.log.getvalue().splitlines() if l.startswith('progress: compressing')]
        self.assertTrue(lines, self.log.getvalue())
        for line in lines:
            parsed = shader_progress(line)
            self.assertIsNotNone(parsed, line)
            self.assertEqual(parsed[0], 'compressing 2 shaders'); self.assertEqual(parsed[2], 2)
        self.assertTrue(any(re.search(r'/2 shaders \(\d+s\)$', l) for l in lines), lines)

    def test_opt_in_is_acknowledged_and_not_reinferred_after_optimization(self):
        self.stage = 'vs'
        calls = []
        self.inference = {}
        # Existing orchestration fixtures expose inference through this property.
        class Once(dict):
            def items(inner):
                calls.append(True)
                if len(calls) != 1: raise AssertionError('Inference ran after address sharing')
                return super().items()
        self.inference = Once({'0':'uint'})
        self.run_export()
        self.assertEqual(len(calls), 1)

    def test_export_does_not_retain_all_translated_modules(self):
        # One 256 KiB OpSourceContinued per module: retaining all 64 products
        # adds 16 MiB even with compression off and a single translation job.
        self.shader_count = 64
        self.extra_spv = struct.pack('<I', (65535 << 16) | 2) + bytes(65534 * 4)
        tracemalloc.start()
        try:
            self.run_export()
            _, peak = tracemalloc.get_traced_memory()
        finally: tracemalloc.stop()
        self.assertLess(peak, 8 * 1024 * 1024, 'export retained the aggregate SPIR-V before writing')
        with dmsv.Bundle(self.out) as b:
            self.assertEqual(len(b.entries), 64)
            self.assertEqual(b.spv(b.entries[-1]), module(self.stage) + self.extra_spv)

    def test_file_backed_export_keeps_remapped_handles(self):
        # The translated file must remain unchanged, but the bundle must contain
        # the adjusted module, including both constants added by remap_handles.
        w = list(struct.unpack(f'<{len(module("cs")) // 4}I', module('cs'))); w[3] = 32
        at = w.index(5 << 16 | 54)
        w[at:at] = [2 << 16 | 20, 7, 4 << 16 | 21, 8, 32, 0,
                    4 << 16 | 32, 9, 7, 8,
                    4 << 16 | 43, 8, 10, 20, 4 << 16 | 43, 8, 11, 0xfffff,
                    4 << 16 | 43, 8, 12, 0x1234]
        at = w.index(1 << 16 | 253)
        w[at:at] = [4 << 16 | 59, 9, 13, 7, 3 << 16 | 62, 13, 12,
                    4 << 16 | 61, 8, 14, 13,
                    5 << 16 | 194, 8, 15, 14, 10, 5 << 16 | 199, 8, 16, 14, 11]
        self.spv_override = struct.pack(f'<{len(w)}I', *w)
        (self.root / 'android_shader_handles.tsv').write_text('0000000000000001 0x1234 0x5678 1\n')
        self.run_export()
        with dmsv.Bundle(self.out) as b:
            spv = b.spv(b.entries[0])
            self.assertIn(struct.pack('<4I', 4 << 16 | 43, 8, 32, 0x1234), spv)
            self.assertIn(struct.pack('<4I', 4 << 16 | 43, 8, 33, 0x5678), spv)
            self.assertEqual(struct.unpack_from('<I', spv, 12)[0], 36)
        translated = next(self.root.glob('shvk_*/0000000000000001.spv'))
        self.assertEqual(translated.read_bytes(), self.spv_override)


class ProductValidation(unittest.TestCase):
    def test_vertex_array_shape_uses_length_values_not_spirv_ids(self):
        import shader_products
        a = shader_products.vertex_input_signature(vertex_module(array_length=4))
        self.assertEqual(a, shader_products.vertex_input_signature(vertex_module(array_length=4, id_offset=20)))
        self.assertNotEqual(a, shader_products.vertex_input_signature(vertex_module(array_length=6)))

    def test_vertex_interface_ignores_ids_but_keeps_types_and_locations(self):
        import shader_products
        signature = shader_products.vertex_input_signature(vertex_module())
        self.assertEqual(signature, shader_products.vertex_input_signature(vertex_module(id_offset=20)))
        for change in (dict(numeric='sint'), dict(numeric='uint'), dict(width=16), dict(channels=2), dict(location=10), dict(component=1)):
            with self.subTest(change=change):
                self.assertNotEqual(signature, shader_products.vertex_input_signature(vertex_module(**change)))

    def test_unlocated_non_builtin_input_is_rejected(self):
        import shader_products
        data = vertex_module()
        words = list(struct.unpack(f'<{len(data)//4}I', data)); at = 5
        while at < len(words):
            count, op = words[at]>>16, words[at]&65535
            if op == 71 and words[at+2] == 30: break
            at += count
        removed = words[:at]+words[at+count:]
        with self.assertRaises(ValueError):
            shader_products.vertex_input_signature(struct.pack(f'<{len(removed)}I', *removed))

    def test_module_header_framing_and_stage_rejected(self):
        import shader_products
        good = module('cs')
        cases = [good[:-1], b'NOPE'+good[4:], good[:4]+struct.pack('<I', 0x10400)+good[8:],
                 good[:16]+struct.pack('<I', 1)+good[20:], good+struct.pack('<I', 0),
                 good+struct.pack('<I', 5<<16|17)]
        for data in cases:
            with self.subTest(data=data[-8:]), self.assertRaises(ValueError): shader_products.validate_spirv(data, 5)
        with self.assertRaises(ValueError): shader_products.validate_spirv(good, 0)
        shader_products.validate_spirv(good, 5)

    def test_storage_binding_requires_matching_metadata(self):
        import shader_products
        binds = [dict(name='cp_s0', binding=3, type='ssbo')]
        res = reflection()
        with self.assertRaises(ValueError): shader_products.validate_bindings(binds, res)
        row = dict(binding=3, slot=0, cb_slot=0, cb_offset=132, flags=1)
        res['sbufs'] = [row]
        shader_products.validate_bindings(binds, res)
        res['sbufs'] = [{**row, 'binding': 4}]
        with self.assertRaises(ValueError): shader_products.validate_bindings(binds, res)

    def test_batch_exit_protocol_requires_complete_matching_summary(self):
        import shader_products
        for code, summary in [(1, ''), (1, 'translated: 0 ok, 2 failed'),
                              (0, 'translated: 0 ok, 1 failed'),
                              (1, 'translated: 1 ok, 0 failed'),
                              (1, 'translated: 0 ok, 1 failed\ncrashed')]:
            with self.subTest(code=code, summary=summary), self.assertRaises(RuntimeError):
                shader_products.check_batch(subprocess.CompletedProcess([], code, summary, ''), 1)
        shader_products.check_batch(subprocess.CompletedProcess([], 1, 'translated: 0 ok, 1 failed\n', ''), 1)

    def test_bundle_inventory_checked_without_reading_payloads_in_both_versions(self):
        import shader_products
        report = {'schema': 1, 'expected': [['0000000000000001', 5]], 'failed': []}
        with tempfile.TemporaryDirectory(prefix='nx2a_shader_products_') as tmp:
            path = Path(tmp) / 'out.dmsv'
            for level in ([0, 3] if dmsv.zstd_mod() else [0]):
                dmsv.write(str(path), [(1, 5, module('cs'), struct.pack('<5I', 0, 0, 1, 1, 1))], level=level)
                with mock.patch.object(dmsv.Bundle, 'spv', side_effect=AssertionError('duplicate module read')), \
                     mock.patch.object(dmsv.Bundle, 'refl', side_effect=AssertionError('duplicate reflection read')):
                    self.assertEqual(shader_products.check_bundle(path, report), (1, 1, True))
                for bad in ({'schema':1,'expected':[['0000000000000002',5]],'failed':[]},
                            {'schema':1,'expected':[['0000000000000001',5]]*2,'failed':[]},
                            {'schema':1,'expected':[['0000000000000001',5]],'failed':[['0000000000000001','missing']]}):
                    with self.assertRaises(ValueError): shader_products.check_bundle(path, bad)
                partial = dict(schema=1, expected=[['0000000000000001',5], ['0000000000000002',5]],
                               failed=[['0000000000000002', 'no output']])
                self.assertEqual(shader_products.check_bundle(path, partial), (1, 2, False))
                dmsv.write(str(path), [], level=level)
                empty = dict(schema=1, expected=[['0000000000000001',5]], failed=[['0000000000000001', 'no output']])
                self.assertEqual(shader_products.check_bundle(path, empty), (0, 1, False))


class ForkPoolInTheRealModuleTest(unittest.TestCase):
    """The harness above execs shader_vk.py's functions with a fork_map of its own, so a fork pool left out of the
    branch failed only on a port. These run the module itself: its imports, and the pool it runs the passes in."""

    def test_shader_vk_imports_the_fork_pool_it_runs_on(self):
        p = subprocess.run([sys.executable, str(TOOLS / 'shader_vk.py'), '--help'], capture_output=True, text=True,
                           env=dict(os.environ, DM_GAME='0100000000010000'))
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn('usage: shader_vk.py', p.stdout)

    @unittest.skipUnless(hasattr(os, 'fork'), 'forkpool forks: where fork does not exist final_map runs in order')
    def test_the_fork_pool_runs_the_work_in_two_children(self):
        snippet = (f'import sys; sys.path.insert(0, {str(ROOT / "nxnative/dm/gfx/tools")!r})\n'
                   'from forkpool import fork_map\n'
                   'print(fork_map(lambda n: n * 2, [1, 2, 3, 4], 2))\n')
        p = subprocess.run([sys.executable, '-c', snippet], capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout.strip(), '[2, 4, 6, 8]')


if __name__ == '__main__': unittest.main()
