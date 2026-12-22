// Exercise the production ROM library code with a synthetic card and art provider.
const fs=require('node:fs'),vm=require('node:vm'),assert=require('node:assert/strict');
const html=fs.readFileSync(__dirname+'/../main/web/index.html','utf8');
const src=html.split('<script>').find(s=>s.includes('const ART_W=')).split('</script>')[0];
new vm.Script(src);
const code=src.slice(src.indexOf('const ART_W='),src.indexOf('async function riEdit('));
function fixture(count,opts={}){
  const rows=Array.from({length:count},(_,i)=>({file:'G'+i+'.NES',name:'',crc:'',art:'0'}));
  const db={crc:{},titles:[],meta:{},base:{}};
  rows.forEach((x,i)=>{
    const title='Game '+i+' (USA)';
    db.crc[i+1]=title;db.titles.push(title);db.meta[title]={year:'1985',publisher:'Default'};
  });
  const el={},posts=[],indexes=[],statuses=[],revoked=[];
  let checksums=0;const rendered=[];
  const c=vm.createContext({
    rows,db,Blob,window:new EventTarget(),URL:{createObjectURL:()=> 'blob:'+posts.length,revokeObjectURL:t=>revoked.push(t)},
    document:{createElement:()=>({getContext:()=>({drawImage(){}}),toBlob:cb=>cb(new Blob(['png']))})},
    $:id=>el[id]??={style:{}},busy(){},log(){},riClose(){},riSrc:()=>'db',
    setTimeout:fn=>fn(),
    async apiFetch(path,opt){
      const u=new URL(path,'http://fixture'),name=u.searchParams.get('path');
      if(u.pathname.endsWith('/crc')){
        const val=String(++checksums);
        if(checksums===opts.stop)vm.runInContext('riStop=true',c);
        if(checksums===opts.fail)throw Error('card read failed');
        return {json:async()=>({ok:true,crc_nohdr:val,crc:'other'})};
      }
      posts.push(u);
      if(name.endsWith('/INDEX.TXT')){
        assert.equal(u.searchParams.has('staged'),false);
        indexes.push(opt.body);
        if(indexes.length===opts.indexFailure)throw Error('index failed');
      }else if(name.endsWith(opts.artFailure||'!'))throw Error('art failed');
      return {json:async()=>({ok:true})};
    },
    status:s=>statuses.push(s),render:()=>rendered.push(rows.filter(x=>x.name).length)
  });
  vm.runInContext(code+`
    ri={dir:'0:/ROMS/NES',rows,extra:[{file:'OTHER.BIN',name:'Kept'}]};riDb=db;
    riStat=status;riRender=render;riFetchArt=async()=>true;riMakeArt=async()=>new Uint8Array(512);
    riDraw=()=>({width:100,height:90});`,c);
  return {c,rows,db,el,posts,indexes,statuses,revoked,rendered,run:async(refresh=false)=>{
    await vm.runInContext(refresh?'riRefreshAll()':'riAutoAll()',c);
    assert(!vm.runInContext('riBulkActive',c));assert.equal(el.busystop.style.display,'none');
    assert(rendered.length>=1);
  }};
}
(async()=>{
  for(const n of [1,7,8,9,17,1000]){
    const f=fixture(n);await f.run();
    assert.deepEqual(f.rendered,Array.from({length:Math.ceil(n/8)},(_,i)=>Math.min(n,8*(i+1))));
    assert.equal(f.indexes.length,Math.ceil(n/8));
    assert.equal(f.posts.length,2*n+f.indexes.length);
    assert(f.posts.filter(u=>!u.searchParams.get('path').endsWith('INDEX.TXT')).every(u=>u.searchParams.get('staged')==='1'));
    assert(f.indexes.every(text=>text.includes('OTHER.BIN\t\tKept')));
    assert.equal(f.rows.filter(x=>x.name).length,n);
    if(n===1000)console.log(n+' ROMs: '+f.posts.length+' file POSTs, '+f.indexes.length+' index writes, '+f.indexes.join('').length+' index bytes');
  }
  let f=fixture(15,{stop:10});await f.run();
  assert.equal(f.indexes.length,2);assert.equal(f.rows.filter(x=>x.name).length,10);
  assert.match(f.statuses.at(-1),/stopped/);
  for(const opts of [{fail:4},{artFailure:'G3.ART'},{artFailure:'G3.THM'}]){
    f=fixture(10,opts);await f.run();assert.equal(f.indexes.length,1);
    assert.equal(f.rows.filter(x=>x.name).length,3);assert(!f.indexes[0].includes('Game 3'));
    assert.match(f.statuses.at(-1),/3 entries saved/);
  }
  f=fixture(20,{indexFailure:2});await f.run();
  assert.equal(f.indexes.length,2);assert.equal(f.rows.filter(x=>x.name).length,8);
  assert.deepEqual(f.rendered,[8,8]);
  assert.equal(f.revoked.length,8);assert.match(f.statuses.at(-1),/index failed/);
  f=fixture(2);delete f.db.crc[1];f.rows[1].name='Hand entered';await f.run();
  assert(f.indexes[0].includes('G0.NES\t1\t\t'));assert(f.indexes[0].includes('Hand entered'));
  f=fixture(1);f.rows[0].crc='missing';await f.run();assert.equal(f.posts.length,0);
  f=fixture(1);Object.assign(f.rows[0],{name:'Custom',publisher:'Mine',crc:'1'});await f.run(true);
  assert(f.indexes[0].includes('Custom\t1985\tMine'));
  f=fixture(1);await vm.runInContext('riPutArt(rows[0],new Uint8Array(512))',f.c);
  assert(f.posts.every(u=>!u.searchParams.has('staged')));
  f=fixture(1);f.rows[0].art='1';f.c.fetch=async()=>({headers:{get:()=> 'application/octet-stream'},arrayBuffer:async()=>new ArrayBuffer(1)});
  await vm.runInContext('riThumbs(ri.dir)',f.c);assert.match(f.el.rithumb0.innerHTML,/blob:/);
  console.log('PASS batch sizes, Stop, CRC, refresh edits, hidden rows, upload/index failures, manual art and thumbnail rendering');
})().catch(e=>{console.error(e);process.exitCode=1});
