#!/usr/bin/env python3
# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
"""Check the preparation of the pinned NATS sources without modifying the downloaded sources, and the patching of
a checkout with cmake/PatchNatsSources.cmake."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = None
VERSION = None
# the files that the module patches in each release (QORE_NATS_PATCHED_FILES_<version>)
FILES_BY_VERSION = {
    '3.12.0': ('msg.c', 'url.c', 'util.c', 'glib/glib_last_error.c', 'micro_endpoint.c', 'glib/glib_gc.c'),
    '3.13.0': ('msg.c', 'url.c', 'util.c', 'glib/glib_last_error.c', 'micro_endpoint.c', 'glib/glib_gc.c',
               'conn.c'),
}
FILES = None


class NatsSourcesTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='nats const sources ')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.source = self.root / 'upstream'
        for file in FILES:
            target = self.source / 'src' / file
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(SOURCE / 'src' / file, target)
        self.project = self.root / 'project'
        self.project.mkdir()
        self.build = self.root / 'build'
        sources = ' '.join(f'"{self.source}/src/{file}"' for file in FILES)
        native = self.project / 'native'
        native.mkdir()
        (native / 'CMakeLists.txt').write_text(f'add_library(nats_static STATIC {sources})\n')
        (self.project / 'CMakeLists.txt').write_text(f'''
cmake_minimum_required(VERSION 3.21...3.31)
project(NatsSourceTest C)
add_subdirectory(native)
include("{ROOT}/cmake/PrepareNatsSources.cmake")
qore_prepare_nats_sources("{self.source}" {VERSION})
get_target_property(prepared nats_static SOURCES)
file(WRITE "${{CMAKE_BINARY_DIR}}/sources.txt" "${{prepared}}")
''')

    def configure(self):
        return subprocess.run(['cmake', '-S', str(self.project), '-B', str(self.build)],
                              text=True, capture_output=True, timeout=30)

    def test_private_copies_preserve_upstream_and_reconfigure_without_rewrites(self):
        original = {file: (self.source / 'src' / file).read_bytes() for file in FILES}
        result = self.configure()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertEqual('', result.stderr)
        copies = [self.build / 'nats-sources' / file for file in FILES]
        compiled = (self.build / 'sources.txt').read_text().split(';')
        self.assertEqual({str(path) for path in copies}, set(compiled))
        for file, copy in zip(FILES, copies):
            self.assertEqual(original[file], (self.source / 'src' / file).read_bytes())
            self.assertNotEqual(original[file], copy.read_bytes())
        times = [copy.stat().st_mtime_ns for copy in copies]
        result = self.configure()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertEqual('', result.stderr)
        self.assertEqual(times, [copy.stat().st_mtime_ns for copy in copies])

    def test_changed_upstream_source_is_rejected(self):
        path = self.source / 'src/msg.c'
        path.write_text(path.read_text() + '\n/* changed upstream */\n')
        result = self.configure()
        self.assertNotEqual(0, result.returncode)
        self.assertIn('source changed: msg.c', result.stderr)

    def test_missing_target_source_is_rejected(self):
        path = self.project / 'native/CMakeLists.txt'
        path.write_text(path.read_text().replace(f'"{self.source}/src/url.c"', ''))
        result = self.configure()
        self.assertNotEqual(0, result.returncode)
        self.assertIn('does not compile expected source:', result.stderr)
        self.assertIn('url.c', result.stderr)


class PatchNatsSourcesTest(unittest.TestCase):
    """cmake/PatchNatsSources.cmake on a copy of the release's files"""
    # upstream e35b7eb2 (nats-io/nats.c#1060): natsGC_collect() refuses objects once the library is shutting down
    REFUSAL = ('    // Objects added to the GC after its shutdown will never be freed.\n'
               '    // Return false instead so the caller frees the object.\n'
               '    if (gc->shutdown)\n'
               '    {\n'
               '        natsMutex_Unlock(gc->lock);\n'
               '        return false;\n'
               '    }\n'
               '\n')

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='nats patch sources ')
        self.addCleanup(temporary.cleanup)
        self.source = Path(temporary.name) / 'checkout'
        for file in FILES:
            target = self.source / 'src' / file
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(SOURCE / 'src' / file, target)

    def patch(self):
        return subprocess.run(['cmake', f'-DNATS_SOURCE_DIR={self.source}', '-P',
                               str(ROOT / 'cmake/PatchNatsSources.cmake')], text=True, capture_output=True,
                              timeout=30)

    def read(self, file):
        return (self.source / 'src' / file).read_text()

    def read_all(self):
        return {file: self.read(file) for file in FILES}

    def test_pristine_is_patched_and_patched_is_left_as_it_is(self):
        original = self.read_all()
        result = self.patch()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn(f"applied the module's fixes to the nats.c v{VERSION} sources", result.stdout)
        for file in FILES:
            self.assertNotEqual(original[file], self.read(file), file)
        patched = self.read_all()
        result = self.patch()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        self.assertIn(f"the nats.c v{VERSION} sources", result.stdout)
        self.assertIn("already have the module's fixes", result.stdout)
        self.assertEqual(patched, self.read_all())

    def test_gc_fix_is_the_upstream_backport_with_the_test_hook(self):
        result = self.patch()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        gc = self.read('glib/glib_gc.c')
        self.assertIn('    natsMutex_Lock(gc->lock);\n\n' + self.REFUSAL
                      + '    // We will signal only if the GC is in the condition wait.\n', gc)
        # the older fix of the module, which freed the leftover objects in nats_freeGC(), is not applied
        self.assertNotIn('natsGCItem *list;\n\n    // qore', gc)
        self.assertIn('void (*qore_nats_gc_thread_exit_hook)(void) = NULL;', gc)
        self.assertIn('        (*qore_nats_gc_thread_exit_hook)();\n\n    natsLib_Release();', gc)

    def test_conn_const_fix(self):
        if 'conn.c' not in FILES:
            self.skipTest(f'conn.c is not patched in {VERSION}')
        result = self.patch()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        conn = self.read('conn.c')
        self.assertIn("                const char *end = strchr(marker, '_');", conn)
        self.assertNotIn("                char *end = strchr(marker, '_');", conn)

    # the older version of the module's GC fix, which freed the leftover objects in nats_freeGC() (module-nats
    # b376378): its patched glib/glib_gc.c, which is the same in 3.12.0 and 3.13.0, and its hash
    OLD_GC_HASH = 'fe63a778dd5e6af619fe8f47ad6ece028467ca27a230eb6a3b00070214c1d467'
    OLD_GC_DRAIN = ('    natsGCList *gc = &(lib->gc);\n'
                    '    natsGCItem *item;\n'
                    '    natsGCItem *list;\n'
                    '\n'
                    '    // qore: the objects collected after the collector thread ended (nats_closeLib() joins it before'
                    ' it waits for the\n'
                    '    // threads that hold references to the library, which can still release objects) are freed'
                    ' here, when no\n'
                    '    // other thread uses the library\n'
                    '    natsMutex_Lock(gc->lock);\n'
                    '    list = gc->head;\n'
                    '    gc->head = NULL;\n'
                    '    natsMutex_Unlock(gc->lock);\n'
                    '    while ((item = list) != NULL)\n'
                    '    {\n'
                    '        list = item->next;\n'
                    '        item->next = NULL;\n'
                    '        (*(item->freeCb))((void*) item);\n'
                    '    }\n'
                    '\n'
                    '    natsThread_Destroy(gc->thread);')

    def test_checkout_with_the_older_gc_fix_is_refused(self):
        result = self.patch()
        self.assertEqual(0, result.returncode, result.stdout + result.stderr)
        # the checkout as the older version of the fixes left it: without the backport of upstream e35b7eb2, and
        # with leftover objects freed in nats_freeGC()
        path = self.source / 'src/glib/glib_gc.c'
        gc = path.read_text()
        self.assertEqual(1, gc.count(self.REFUSAL))
        gc = gc.replace(self.REFUSAL, '')
        copyright = '// Copyright 2015-2026 The NATS Authors'
        self.assertEqual(1, gc.count(copyright))
        gc = gc.replace(copyright, '// Copyright 2015-2024 The NATS Authors')
        destroy = '    natsGCList *gc = &(lib->gc);\n\n    natsThread_Destroy(gc->thread);'
        self.assertEqual(1, gc.count(destroy))
        gc = gc.replace(destroy, self.OLD_GC_DRAIN)
        self.assertEqual(self.OLD_GC_HASH, hashlib.sha256(gc.encode()).hexdigest())
        path.write_text(gc)
        changed = self.read_all()
        result = self.patch()
        self.assertNotEqual(0, result.returncode)
        # CMake wraps the message
        error = ' '.join(result.stderr.split())
        self.assertIn('are neither those of a supported release', error)
        self.assertIn('also by an older version of the fixes (fetch the release again then)', error)
        self.assertEqual(changed, self.read_all())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-dir', type=Path, required=True)
    parser.add_argument('--version', choices=sorted(FILES_BY_VERSION), default='3.12.0',
                        help='the nats.c release of the sources (default: 3.12.0, the bundled one)')
    args, tests = parser.parse_known_args()
    SOURCE = args.source_dir.resolve()
    VERSION = args.version
    FILES = FILES_BY_VERSION[VERSION]
    unittest.main(argv=[__file__, *tests])
