#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
"""Release archive privacy and payload-preservation regressions."""
import io
from pathlib import Path
import tarfile
import tempfile
import unittest

from archive import create_archive, inventory, repack


class ArchiveTests(unittest.TestCase):
    def test_repack_preserves_payload_and_links_without_private_headers(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, result = root / 'old.tgz', root / 'new.tgz'
            with tarfile.open(source, 'w:gz') as archive:
                member = tarfile.TarInfo('long/' + 'nested/' * 20 + 'payload')
                data = bytes(range(256))
                member.size, member.mode = len(data), 0o755
                member.uid, member.gid = 501, 20
                member.uname, member.gname = 'private-account', 'private-group'
                member.mtime = 1234567890.5
                member.pax_headers = {'comment': 'private build context'}
                archive.addfile(member, io.BytesIO(data))
                link = tarfile.TarInfo('link')
                link.type, link.linkname = tarfile.SYMTYPE, member.name
                archive.addfile(link)
            repack(source, result)
            self.assertEqual(inventory(source), inventory(result, normalized=True))

    def test_recursive_creation_is_deterministic(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'tree/empty').mkdir(parents=True)
            (root / 'tree/data').write_bytes(b'unchanged\x00payload')
            for name in ('one.tgz', 'two.tgz'):
                with create_archive(root / name) as archive:
                    archive.add(root / 'tree', arcname='source')
                inventory(root / name, normalized=True)
            self.assertEqual((root / 'one.tgz').read_bytes(), (root / 'two.tgz').read_bytes())

    def test_input_cannot_be_overwritten(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'same.tgz'
            source.write_bytes(b'untouched')
            with self.assertRaises(ValueError):
                repack(source, source)
            self.assertEqual(source.read_bytes(), b'untouched')


if __name__ == '__main__':
    unittest.main()
