#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
"""Create release tarballs without local ownership or timestamp metadata.

CLI: archive.py INPUT.tar.gz OUTPUT.tar.gz
Normalizes archive headers without extracting or changing member contents.
"""
from contextlib import contextmanager
import copy
import gzip
import hashlib
from pathlib import Path
import sys
import tarfile


def normalize(member):
    member = copy.copy(member)
    member.uid = member.gid = 0
    member.uname = member.gname = ''
    member.mtime = 0
    member.pax_headers = {}
    return member


class ReleaseTar(tarfile.TarFile):
    def add(self, name, arcname=None, recursive=True, *, filter=None):
        if filter is not None and filter is not normalize:
            raise ValueError('ReleaseTar owns the metadata filter')
        return super().add(name, arcname, recursive, filter=normalize)


@contextmanager
def create_archive(path):
    with open(path, 'wb') as raw:
        with gzip.GzipFile(filename='', mode='wb', fileobj=raw, mtime=0) as zipped:
            with ReleaseTar.open(fileobj=zipped, mode='w', format=tarfile.PAX_FORMAT) as archive:
                yield archive


def inventory(path, normalized=False):
    result = []
    with tarfile.open(path) as archive:
        for member in archive:
            if normalized:
                assert (member.uid, member.gid, member.uname, member.gname, member.mtime) == (0, 0, '', '', 0)
                assert set(member.pax_headers) <= {'path', 'linkpath'}
            digest = hashlib.sha256(archive.extractfile(member).read()).hexdigest() if member.isfile() else None
            result.append((member.name, member.type, member.linkname, member.mode, member.size, digest))
    return result


def repack(source, destination):
    if Path(source).resolve() == Path(destination).resolve():
        raise ValueError('Input and output must be different files')
    with tarfile.open(source) as old, create_archive(destination) as new:
        for member in old:
            new.addfile(normalize(member), old.extractfile(member) if member.isfile() else None)
    assert inventory(source) == inventory(destination, normalized=True)


if __name__ == '__main__':
    repack(sys.argv[1], sys.argv[2])
    print('Normalized headers; every member name, mode, type and content verified unchanged')
