/* node tools/appearance_test.js: the browser's actual TLBG converter. */
const assert=require('node:assert/strict');
const {apPath,apRect,apDimensions,apEncode,apValidate,apPixels,apBackup,apRestore}=require('../main/web/appearance.js');
let checks=0;
function check(fn){fn();checks++}
check(()=>assert.equal(apPath('Atari 2600','logo'),'0:/THEMES/DEFAULT/Atari 2600 logo.TLB'));
check(()=>assert.equal(apPath('Bad/:*?"<>|\\\x01','title'),'0:/THEMES/DEFAULT/Bad__________ title.TLB'));
check(()=>assert.throws(()=>apPath('NES','invalid')));
check(()=>assert.deepEqual(apRect(200,100,100,100,'cover'),[-50,0,200,100]));
check(()=>assert.deepEqual(apRect(200,100,100,100,'cover',1,0),[-100,0,200,100]));
check(()=>assert.deepEqual(apRect(100,200,100,100,'contain'),[25,0,50,100]));
for(const kind of ['logo','title'])for(const [sw,sh] of [[1,2000],[2000,1],[5000,5000],[192,140],[784,48]]){
 const [w,h,iw,ih]=apDimensions(sw,sh,kind),px=new Uint8ClampedArray(w*h*4);
 for(let i=0;i<px.length;i+=4)px.set([255,0,0,255],i);
 const tlb=apEncode(px,w,h,true);
 check(()=>assert.deepEqual(apValidate(tlb,kind),[w,h]));
 check(()=>assert.ok(iw<=w&&ih===h));
 const out=apPixels(tlb,kind).rgba;
 check(()=>assert.deepEqual(out,px));
}
const px=new Uint8ClampedArray([0,0,0,0,0,0,0,255,255,0,0,255,0,255,0,127]);
const transparent=apEncode(px,4,1,true);
check(()=>assert.equal(transparent[1536],0));
check(()=>assert.notEqual(transparent[1537],0)); // opaque black must not become transparent
check(()=>assert.equal(transparent[1539],0));
check(()=>assert.deepEqual([...apPixels(transparent,'logo').rgba],[0,0,0,0,0,0,0,255,255,0,0,255,0,0,0,0]));
const clear=apEncode(new Uint8ClampedArray(32*48*4),32,48,true);
check(()=>assert.ok(clear.subarray(1536).every(v=>v===0)));
check(()=>assert.throws(()=>apValidate(transparent,'background')));
check(()=>assert.throws(()=>apValidate(transparent.subarray(0,1537),'logo')));
const wrong=transparent.slice();wrong[4]=2;check(()=>assert.throws(()=>apValidate(wrong,'logo')));
check(()=>assert.throws(()=>apValidate(apEncode(new Uint8ClampedArray(72*49*4),72,49,true),'title')));
// Actual full-screen conversion: palette bounded, complete, deterministic, opaque.
const w=1024,h=600,full=new Uint8ClampedArray(w*h*4);
for(let y=0;y<h;y++)for(let x=0;x<w;x++){const i=(y*w+x)*4;full.set([x%256,y%256,(x+y)%256,255],i)}
const t=performance.now(),bg=apEncode(full,w,h,false,true);
check(()=>assert.equal(bg.length,615936));
check(()=>assert.deepEqual(apValidate(bg,'background'),[w,h]));
check(()=>assert.ok(apPixels(bg,'background').rgba.every((v,i)=>i%4!==3||v===255)));
check(()=>assert.deepEqual(apEncode(full,w,h,false,true),bg));
check(()=>assert.deepEqual(apRestore(apBackup(bg,'background'),'background'),bg));
check(()=>assert.throws(()=>apRestore(apBackup(bg,'background'),'logo')));
check(()=>assert.throws(()=>apRestore('{}','background')));
console.log(`PASS: ${checks} checks; full background conversion ${Math.round(performance.now()-t)} ms (two runs)`);
if(process.argv[2])require('node:fs').writeFileSync(process.argv[2],bg);
