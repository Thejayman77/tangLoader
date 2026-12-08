#!/usr/bin/env python3
"""Run production tab/startup JS with deferred folder responses."""
import pathlib,subprocess,tempfile,sys
root=pathlib.Path(__file__).resolve().parents[1]
p=pathlib.Path(sys.argv[1]) if len(sys.argv)>1 else root/'main/web/index.html'
s=p.read_text()
a=s.index('const sectionTabs=');b=s.index("document.querySelector('.tabs')",a)
startup=s[s.index('refresh();statesGet();'):s.index('</script>',s.index('refresh();statesGet();'))]
js=r'''
const vm=require('node:vm'), assert=require('node:assert/strict');
const source=SOURCE, startup=STARTUP;
async function check(initial){
 const els=new Map();let calls=0,resolves=[];
 const $=id=>{if(!els.has(id))els.set(id,{attrs:{},setAttribute(k,v){this.attrs[k]=v},getAttribute(k){return String(this.attrs[k])}});return els.get(id)};
 const context={$,Promise,localStorage:{setItem(){}},location:{hash:''},history:{pushState(){}},window:{scrollTo(){}},refresh(){},statesGet(){},fwInfo(){},setInterval(){},
 riFolders(){calls++;return new Promise(resolve=>resolves.push(resolve))}};
 vm.createContext(context);vm.runInContext(source,context);vm.runInContext(`selectTab('${initial}',false)`,context);
 assert.equal(calls,0,'restoring tab must wait for page initialization');
 vm.runInContext(startup,context);
 assert.equal(calls,initial==='library'?1:0,'hidden library must not scan card on startup');
 vm.runInContext("selectTab('library');selectTab('board');selectTab('library')",context);
 assert.equal(calls,1,'reuse pending scan');
 vm.runInContext('folderListReady=true',context);resolves.shift()();await Promise.resolve();await Promise.resolve();
 vm.runInContext("selectTab('board');selectTab('library')",context);assert.equal(calls,1,'reuse loaded folder list');
 vm.runInContext("folderListReady=false;selectTab('board');selectTab('library')",context);assert.equal(calls,2);
 resolves.shift()();await Promise.resolve();await Promise.resolve();
 vm.runInContext("selectTab('board');selectTab('library')",context);assert.equal(calls,3,'failed load can retry');
}
(async()=>{await check('board');await check('library');console.log('PASS production page JS: no hidden-library startup scan, saved library loads, pending/cache reuse, retry after failure')})().catch(e=>{console.error(e);process.exitCode=1});
'''
import json
js=js.replace('SOURCE',json.dumps(s[a:b])).replace('STARTUP',json.dumps(startup))
with tempfile.TemporaryDirectory() as tmp:
 t=pathlib.Path(tmp)/'test.js';t.write_text(js);subprocess.run(['node',str(t)],check=True)
