#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
"""Export committed source trees for PRIVATE release review, without git history.
No refs are created or pushed. This is not license clearance or a release pack.
Usage: export_sources.py --workspace PATH --policy FILE --out NEW_DIRECTORY
"""
import argparse
import fnmatch
import hashlib
import json
from pathlib import Path, PurePosixPath
import subprocess


def git(repo, *args):
    return subprocess.check_output(['git', '-C', str(repo), *args])


def excluded(path, rules):
    for rule in rules:
        if 'glob' in rule:  # fnmatch pattern on the whole path, e.g. CHECKPOINT*.md
            if fnmatch.fnmatchcase(path, rule['glob']):
                return rule['reason']
            continue
        match = rule['path']
        if path == match or (match.endswith('/') and path.startswith(match)):
            return rule['reason']
    if PurePosixPath(path).suffix.lower() in ('.fs', '.tlc'):
        return 'Bitstreams/core payloads belong in reviewed binary packages, not source trees.'
    return None


def export(workspace, policy_path, output):
    raw = policy_path.read_bytes()
    policy = json.loads(raw)
    prepared = []
    # Validate every input before creating any output. Never silently omit edits.
    for name, config in policy['repositories'].items():
        if PurePosixPath(name).name != name or name in ('.', '..'):
            raise ValueError('unsafe repository name')
        repo = workspace / name
        if git(repo, 'status', '--porcelain', '--untracked-files=normal').strip():
            raise ValueError(f'{name}: working tree is not clean; commit or isolate changes first')
        commit = git(repo, 'rev-parse', 'HEAD').decode().strip()
        entries = []
        rules = policy.get('common_excludes', []) + config.get('exclude', [])
        submodules = {}
        def collect(blob_repo, revision, prefix=''):
            for entry in git(blob_repo, 'ls-tree', '-rz', '--full-tree', revision).split(b'\0'):
                if not entry: continue
                meta, raw_path = entry.split(b'\t', 1)
                mode, kind, oid = meta.decode().split()
                relative = raw_path.decode('utf-8')
                path = prefix + relative
                if PurePosixPath(path).is_absolute() or '..' in PurePosixPath(path).parts:
                    raise ValueError(f'{name}: unsafe path')
                reason = excluded(path, rules)
                if not reason and kind == 'commit':
                    if path not in config.get('vendor_submodules', []):
                        raise ValueError(f'{name}/{path}: submodule needs an explicit packaging decision')
                    subrepo = blob_repo / relative
                    if not subrepo.is_dir() or git(subrepo, 'rev-parse', 'HEAD').decode().strip() != oid:
                        raise ValueError(f'{name}/{path}: submodule does not match recorded revision')
                    if git(subrepo, 'status', '--porcelain', '--untracked-files=normal').strip():
                        raise ValueError(f'{name}/{path}: submodule is dirty')
                    submodules[path] = oid
                    collect(subrepo, oid, path + '/')
                    continue
                if not reason and (kind != 'blob' or mode not in ('100644', '100755')):
                    raise ValueError(f'{name}/{path}: symlink needs an explicit packaging decision')
                entries.append((path, mode, oid, reason, blob_repo))
        collect(repo, commit)
        prepared.append((name, repo, commit, entries, submodules))
    output.mkdir(parents=True, exist_ok=False)
    report = {'status': 'PRIVATE REVIEW ONLY - NOT CLEARED FOR PUBLICATION',
              'policy_sha256': hashlib.sha256(raw).hexdigest(), 'repositories': {}}
    for name, repo, commit, entries, submodules in prepared:
        record = {'commit': commit, 'vendored_submodules': submodules, 'included': [], 'excluded': []}
        for path, mode, oid, reason, blob_repo in entries:
            if reason:
                record['excluded'].append({'path': path, 'reason': reason})
                continue
            data = git(blob_repo, 'cat-file', 'blob', oid)
            dest = output / name / path
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
            dest.chmod(0o755 if mode == '100755' else 0o644)
            record['included'].append({'path': path, 'sha256': hashlib.sha256(data).hexdigest(), 'mode': mode})
        report['repositories'][name] = record
    (output / 'SOURCE-MANIFEST.json').write_text(json.dumps(report, indent=2)+'\n')
    (output / 'REVIEW-ONLY.txt').write_text(report['status']+'\nNo Git history exported. Review licenses, assets, build inputs and binaries separately.\n')
    return report


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--workspace', type=Path, required=True)
    p.add_argument('--policy', type=Path, required=True)
    p.add_argument('--out', type=Path, required=True)
    args=p.parse_args()
    result=export(args.workspace.resolve(),args.policy.resolve(),args.out.resolve())
    for name,record in result['repositories'].items():
        print(f"{name}: {len(record['included'])} files, {len(record['excluded'])} excluded, {record['commit'][:12]}")

if __name__=='__main__': main()
