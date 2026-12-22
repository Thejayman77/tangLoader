#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
"""Bounded secret-pattern and asset inventory scan of an exported source tree.
Reports locations, never matched secrets. This is a review aid, not clearance.
Usage: scan_review.py EXPORT_DIRECTORY REPORT.json
Scan before building inside the export so build products are not included.
"""
import hashlib
import io
import json
from pathlib import Path
import re
import sys
import zipfile

PATTERNS={
    'private-key':rb'-----BEGIN (?:RSA |EC |DSA |OPENSSH )?PRIVATE KEY-----',
    'github-token':rb'\bgh[pousr]_[A-Za-z0-9]{36,255}\b|\bgithub_pat_[A-Za-z0-9_]{50,255}\b',
    'aws-access-id':rb'\b(?:AKIA|ASIA)[A-Z0-9]{16}\b',
    'openai-token':rb'\bsk-(?:proj-|svcacct-)?[A-Za-z0-9_-]{40,255}\b',
    'slack-token':rb'\bxox[baprs]-[A-Za-z0-9-]{20,255}\b',
}
# Private data that must not appear in a public export (reported by location).
PRIVATE={
    'home-path':rb'/Users/[A-Za-z0-9_.-]+/|/home/(?:jay|ubuntu)/',
    'lan-address':rb'\b192\.168\.50\.\d{1,3}\b',  # the home LAN; QEMU 10.0.2.x and doc examples are fine
    'private-host':rb'tj' rb'm77|main' rb'server',  # split so this file does not match itself
    'email':rb'[A-Za-z0-9._%+-]+@(?:gmail\.com|icloud\.com|privaterelay\.appleid\.com|me\.com)',
}
ASSETS={'.bin','.rom','.hex','.mif','.zip','.rar','.exe','.com','.pdf','.png','.jpg','.jpeg','.bdf','.ttf','.woff','.woff2'}
LIMIT=32*1024*1024


def matches(data,label,patterns=PATTERNS):
    return [{'path':label,'rule':rule,'line':data[:m.start()].count(b'\n')+1}
            for rule,pattern in patterns.items() for m in re.finditer(pattern,data)]


def scan(root):
    result={'status':'pattern scan only; NOT license/security clearance','files':0,
            'secret_pattern_findings':[],'private_findings':[],'assets':[],'skipped':[],'zip_members':0}
    for p in sorted(root.rglob('*')):
        if not p.is_file():continue
        name=p.relative_to(root).as_posix()
        if p.is_symlink():result['skipped'].append({'path':name,'reason':'symlink'});continue
        if p.stat().st_size>LIMIT:result['skipped'].append({'path':name,'reason':'file size limit'});continue
        data=p.read_bytes();result['files']+=1
        result['secret_pattern_findings']+=matches(data,name)
        result['private_findings']+=matches(data,name,PRIVATE)
        if p.suffix.lower() in ASSETS:
            result['assets'].append({'path':name,'bytes':len(data),'sha256':hashlib.sha256(data).hexdigest()})
        if p.suffix.lower()=='.rar':
            result['skipped'].append({'path':name,'reason':'RAR member contents not inspected; explicit review or exclusion required'})
        if p.suffix.lower()=='.zip':
            try:
                with zipfile.ZipFile(io.BytesIO(data)) as z:
                    total=0
                    for info in z.infolist():
                        if info.is_dir():continue
                        label=name+'!'+info.filename;total+=info.file_size
                        if info.file_size>LIMIT or total>LIMIT:
                            result['skipped'].append({'path':label,'reason':'ZIP expanded size limit'});continue
                        if info.flag_bits & 1:
                            result['skipped'].append({'path':label,'reason':'encrypted ZIP member'});continue
                        content=z.read(info);result['zip_members']+=1
                        result['secret_pattern_findings']+=matches(content,label)
                        if info.filename.lower().endswith('.zip'):
                            result['skipped'].append({'path':label,'reason':'nested archive not recursively scanned'})
            except (zipfile.BadZipFile,RuntimeError) as e:
                result['skipped'].append({'path':name,'reason':type(e).__name__})
    return result

if __name__=='__main__':
    if len(sys.argv)!=3:raise SystemExit(__doc__)
    report=scan(Path(sys.argv[1]))
    Path(sys.argv[2]).write_text(json.dumps(report,indent=2)+'\n')
    print(f"{report['files']} files, {report['zip_members']} ZIP members, {len(report['secret_pattern_findings'])} pattern findings, {len(report['private_findings'])} private-data findings, {len(report['assets'])} asset entries, {len(report['skipped'])} skipped items")
