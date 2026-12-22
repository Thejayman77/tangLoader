// Run the production network and catalog refresh functions against a fake board.
const assert=require('node:assert/strict'),vm=require('node:vm'),fs=require('node:fs');
const html=fs.readFileSync(__dirname+'/../main/web/index.html','utf8');
const js=html.slice(html.indexOf('let hostEdited='),html.indexOf('function running()'));
const els={},errors=[];
let state={catalog:'bootA-0-0',hostname:'tangloader',saved_hostname:'tangloader',storage:{},fpga:{}};
let reads=0,lists=0,save='',fail=false;
const ctx=vm.createContext({
  $:id=>els[id]??={},render(){},log:m=>errors.push(m),apEntries(){},
  volGet(){},usbGet(){},st:null,cores:[],
  apiFetch:async url=>{save=url;return {ok:true,json:async()=>({ok:true})}},
  fetch:async url=>{
    if(url==='/api/state'){reads++;return {json:async()=>({...state})}}
    assert.equal(url,'/api/cores');lists++;
    return {json:async()=>fail?{}:[{id:lists}]};
  }
});
vm.runInContext(js,ctx);
const run=s=>vm.runInContext(s,ctx);
(async()=>{
  await run('refresh()');
  for(let i=0;i<100;i++)await run('refresh(true)');
  assert.equal(lists,1);
  assert.equal(reads,101);
  assert.equal(els.hostlabel.value,'tangloader');
  els.hostlabel.value='living-room';
  await run('hostEdited=true;refresh(true)');
  assert.equal(els.hostlabel.value,'living-room');
  await run('saveHostname()');
  assert.equal(save,'/api/hostname?name=living-room');
  state.saved_hostname='living-room';
  await run('refresh(true)');
  assert.match(els.hostnote.textContent,/living-room.local/);
  for(const catalog of ['bootA-0-1','bootA-1-1','bootB-1-1']){
    state.catalog=catalog;
    await run('Promise.all([refresh(true),refresh(true)])');
  }
  assert.equal(lists,4);
  await run('refresh()');assert.equal(lists,5);
  fail=true;state.catalog='bootB-2-1';
  await run('refresh(true)');assert.equal(ctx.cores[0].id,5);
  assert.equal(errors.length,1);
  fail=false;await run('refresh(true)');assert.equal(ctx.cores[0].id,7);
  delete state.catalog;
  await run('refresh(true)');await run('refresh(true)');assert.equal(lists,9);
  // The appearance form must consume the latest list even if no new poll runs.
  const source=fs.readFileSync(__dirname+'/../main/web/appearance.js','utf8');
  const fields={apEntry:{options:[],replaceChildren(...items){this.options=items}},apFields:{},apStatus:{}};
  const view=vm.createContext({$:id=>fields[id],cores:[],Option:function(name){this.value=name},log(){}});
  vm.runInContext(source.slice(source.indexOf('const ap={'),source.indexOf('function apShow(')),view);
  for(const failSave of [false,true]){
    let finish;
    view.work=()=>new Promise((resolve,reject)=>{finish=failSave?()=>reject(Error('write failed')):resolve});
    const work=vm.runInContext("ap.entry='Custom';ap.dirty=true;apWork('Saving',work)",view);
    const name=failSave?'Atari':'NES';
    view.cores=[{id:2,main:true,sys:name}];
    vm.runInContext('apEntries()',view);
    assert(!fields.apEntry.options.some(o=>o.value===name));
    finish();await work;
    assert(fields.apEntry.options.some(o=>o.value===name));
    assert.equal(fields.apEntry.value,'Custom');assert(vm.runInContext('ap.dirty&&!apEntriesPending',view));
  }
  console.log('PASS deferred appearance refresh after success and failure');
  console.log('PASS 100 unchanged polls, revision changes, restart, overlap, manual refresh, retry, older firmware and name editing');
})().catch(e=>{console.error(e);process.exitCode=1});
