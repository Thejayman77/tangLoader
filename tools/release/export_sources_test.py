#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from export_sources import export

class ExportTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory(); self.addCleanup(self.tmp.cleanup)
        self.root=Path(self.tmp.name); self.repo=self.root/'project';self.repo.mkdir()
        self.run_git('init','-q');self.run_git('config','user.email','test@example.invalid');self.run_git('config','user.name','Test')
        (self.repo/'source.c').write_text('version one\n')
        (self.repo/'private.bin').write_bytes(b'private backup')
        (self.repo/'core.fs').write_bytes(b'bitstream')
        self.run_git('add','.');self.run_git('commit','-qm','initial with private content')
        (self.repo/'source.c').write_text('version two\n')
        self.run_git('commit','-qam','source update')
        self.policy=self.root/'policy.json';self.policy.write_text(json.dumps({'repositories':{'project':{'exclude':[{'path':'private.bin','reason':'private recovery'}]}}}))
        self.out=self.root/'export'
    def run_git(self,*args):
        return subprocess.check_output(['git','-C',str(self.repo),*args])
    def test_snapshot_and_exclusions(self):
        refs=self.run_git('show-ref')
        result=export(self.root,self.policy,self.out)
        self.assertEqual((self.out/'project/source.c').read_text(),'version two\n')
        self.assertFalse((self.out/'project/.git').exists())
        self.assertFalse((self.out/'project/private.bin').exists())
        self.assertFalse((self.out/'project/core.fs').exists())
        self.assertEqual(len(result['repositories']['project']['excluded']),2)
        self.assertEqual(refs,self.run_git('show-ref'))
    def test_dirty_refused(self):
        (self.repo/'source.c').write_text('uncommitted')
        with self.assertRaises(ValueError):export(self.root,self.policy,self.out)
        self.assertFalse(self.out.exists())
    def test_untracked_refused(self):
        (self.repo/'new.c').write_text('uncommitted')
        with self.assertRaises(ValueError):export(self.root,self.policy,self.out)
    def test_symlink_refused(self):
        (self.repo/'escape').symlink_to('../../outside')
        self.run_git('add','escape');self.run_git('commit','-qm','symlink')
        with self.assertRaises(ValueError):export(self.root,self.policy,self.out)
        self.assertFalse(self.out.exists())
    def test_pinned_submodule_vendored(self):
        vendor=self.root/'vendor';vendor.mkdir()
        def vg(*args):
            return subprocess.check_output(['git','-C',str(vendor),*args])
        vg('init','-q');vg('config','user.email','test@example.invalid');vg('config','user.name','Test')
        (vendor/'chip.v').write_text('module chip; endmodule\n')
        vg('add','.');vg('commit','-qm','vendor')
        self.run_git('-c','protocol.file.allow=always','submodule','add','-q',str(vendor),'chip')
        self.run_git('commit','-qam','pin vendor')
        with self.assertRaises(ValueError):export(self.root,self.policy,self.out)
        policy=json.loads(self.policy.read_text())
        policy['repositories']['project']['vendor_submodules']=['chip']
        self.policy.write_text(json.dumps(policy))
        result=export(self.root,self.policy,self.out)
        self.assertEqual((self.out/'project/chip/chip.v').read_text(),'module chip; endmodule\n')
        self.assertEqual(result['repositories']['project']['vendored_submodules']['chip'],vg('rev-parse','HEAD').decode().strip())
        self.assertFalse((self.out/'project/chip/.git').exists())

    def test_existing_destination_preserved(self):
        self.out.mkdir();(self.out/'keep').write_text('keep')
        with self.assertRaises(FileExistsError):export(self.root,self.policy,self.out)
        self.assertEqual((self.out/'keep').read_text(),'keep')

if __name__=='__main__':unittest.main()
