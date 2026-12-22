/* Loader appearance: browser-only image preparation, TLBG v1 on the card.
 * Pure conversion helpers are also exercised by tools/appearance_test.js. */
'use strict';
const AP_LIMITS={background:[1024,600,608],logo:[192,140,160],title:[784,48,56]};
function apPath(entry,kind){
  if(!Object.hasOwn(AP_LIMITS,kind)||!entry)throw new Error('Choose an entry and picture.');
  const name=entry.replace(/[\/\\:*?"<>|\x00-\x1f]/g,'_');
  return '0:/THEMES/DEFAULT/'+name+(kind==='background'?'':' '+kind)+'.TLB';
}
function apRect(sw,sh,w,h,fit,x=.5,y=.5){
  const scale=fit==='cover'?Math.max(w/sw,h/sh):Math.min(w/sw,h/sh);
  return [(w-sw*scale)*x,(h-sh*scale)*y,sw*scale,sh*scale];
}
function apDimensions(sw,sh,kind){
  const [mw,mh,rows]=AP_LIMITS[kind];
  if(kind==='background')return [mw,mh,mw,mh];
  const scale=Math.min(1,mw/sw,mh/sh),iw=Math.max(1,Math.round(sw*scale)),h=Math.max(1,Math.round(sh*scale));
  let w=Math.ceil(iw/4)*4;
  // Whole card sectors may spill beyond the last image line. Pad narrow
  // images transparently until even that spill fits the SDRAM allocation.
  while(1+Math.ceil(Math.ceil(w*h/512)*512/w)>rows)w+=4;
  if(w>mw)throw new Error('Picture does not fit.');
  return [w,h,iw,h];
}
function apValidate(file,kind){
  const [mw,mh,rows]=AP_LIMITS[kind];
  if(file.length<1536||file.length>1024*1024||String.fromCharCode(...file.subarray(0,4))!=='TLBG'||file[4]!==1)throw new Error('Not a loader picture (TLB version 1).');
  const d=new DataView(file.buffer,file.byteOffset,file.byteLength),w=d.getUint16(6,true),h=d.getUint16(8,true);
  if(!w||!h||w>mw||h>mh||(kind==='background'&&(w!==mw||h!==mh))||1+Math.ceil(Math.ceil(w*h/512)*512/w)>rows||file.length<1536+w*h)
    throw new Error('Picture has the wrong dimensions for '+kind+'.');
  return [w,h];
}
/* Weighted median cut over a 5-bit RGB histogram: bounded work even for a
 * full-screen background. Palette colors retain the original 8-bit averages. */
function apEncode(rgba,w,h,transparent,dither=false){
  if(rgba.length!==w*h*4)throw new Error('Invalid pixel data.');
  const hist=new Map(),key=(r,g,b)=>(r>>3)<<10|(g>>3)<<5|(b>>3);
  for(let i=0;i<rgba.length;i+=4){
    if(transparent&&rgba[i+3]<128)continue;
    const k=key(rgba[i],rgba[i+1],rgba[i+2]);let v=hist.get(k);
    if(!v){v={key:k,n:0,s:[0,0,0]};hist.set(k,v)}
    v.n++;for(let c=0;c<3;c++)v.s[c]+=rgba[i+c];
  }
  const items=[...hist.values()];for(const v of items)v.rgb=v.s.map(n=>n/v.n);
  function box(a){
    let axis=0,range=0,count=0;
    for(const v of a)count+=v.n;
    for(let c=0;c<3;c++){let lo=255,hi=0;for(const v of a){lo=Math.min(lo,v.rgb[c]);hi=Math.max(hi,v.rgb[c])}if(hi-lo>range){range=hi-lo;axis=c}}
    return {a,axis,score:a.length>1?range*Math.sqrt(count):0,count};
  }
  const boxes=items.length?[box(items)]:[],max=transparent?255:256;
  while(boxes.length<max){
    let best=-1,score=0;boxes.forEach((b,i)=>{if(b.score>score){best=i;score=b.score}});
    if(best<0)break;
    const b=boxes[best],a=b.a.sort((x,y)=>x.rgb[b.axis]-y.rgb[b.axis]);let count=0,mid=0;
    do{count+=a[mid++].n}while(mid<a.length-1&&count<b.count/2);
    boxes.splice(best,1,box(a.slice(0,mid)),box(a.slice(mid)));
  }
  const file=new Uint8Array(1536+w*h),dv=new DataView(file.buffer),map=new Uint8Array(32768),offset=transparent?1:0;
  file.set([84,76,66,71,1]);dv.setUint16(6,w,true);dv.setUint16(8,h,true);
  boxes.forEach((b,j)=>{
    const sums=[0,0,0];for(const v of b.a){map[v.key]=j+offset;for(let c=0;c<3;c++)sums[c]+=v.s[c]}
    file.set(sums.map(n=>Math.round(n/b.count)),512+(j+offset)*4);
  });
  if(dither&&!transparent&&boxes.length){
    // Nearest-color lookup plus error diffusion keeps smooth backgrounds
    // from turning into visible rectangular bands after palette reduction.
    for(let k=0;k<32768;k++){
      const rgb=[((k>>10)&31)*8+4,((k>>5)&31)*8+4,(k&31)*8+4];let best=Infinity,index=0;
      for(let j=0;j<boxes.length;j++){
        const p=512+j*4,d=2*(rgb[0]-file[p])**2+4*(rgb[1]-file[p+1])**2+3*(rgb[2]-file[p+2])**2;
        if(d<best){best=d;index=j}
      }
      map[k]=index;
    }
    let curr=new Float32Array((w+2)*3),next=new Float32Array((w+2)*3);
    for(let y=0;y<h;y++){
      for(let x=0;x<w;x++){
        const i=y*w+x,e=(x+1)*3,rgb=[0,1,2].map(c=>Math.max(0,Math.min(255,rgba[i*4+c]+curr[e+c])));
        const j=map[key(...rgb)];file[1536+i]=j;
        for(let c=0;c<3;c++){
          const error=rgb[c]-file[512+j*4+c];
          curr[e+3+c]+=error*7/16;next[e-3+c]+=error*3/16;next[e+c]+=error*5/16;next[e+3+c]+=error/16;
        }
      }
      [curr,next]=[next,curr];next.fill(0);
    }
  }else for(let i=0;i<w*h;i++)file[1536+i]=transparent&&rgba[i*4+3]<128?0:map[key(rgba[i*4],rgba[i*4+1],rgba[i*4+2])];
  return file;
}
function apPixels(file,kind){
  const [w,h]=apValidate(file,kind),rgba=new Uint8ClampedArray(w*h*4);
  for(let i=0;i<w*h;i++){const k=file[1536+i],p=512+k*4;rgba.set([file[p],file[p+1],file[p+2],kind!=='background'&&k===0?0:255],i*4)}
  return {w,h,rgba};
}


function apBackup(file,kind){
  apValidate(file,kind);let raw='';
  for(let i=0;i<file.length;i+=16384)raw+=String.fromCharCode(...file.subarray(i,i+16384));
  return JSON.stringify({format:'tangLoader-picture',version:1,kind,data:btoa(raw)});
}
function apRestore(text,kind){
  const b=JSON.parse(text);
  if(b.format!=='tangLoader-picture'||b.version!==1||b.kind!==kind||typeof b.data!=='string'||b.data.length>1400000)
    throw new Error('Choose a tangLoader backup for this picture type.');
  const file=Uint8Array.from(atob(b.data),c=>c.charCodeAt(0));apValidate(file,kind);return file;
}

const ap={entry:'',kind:'background',file:null,bitmap:null,dirty:false,working:false};
function apStatus(text,error=false){$('apStatus').textContent=text;$('apStatus').className=error?'bad':'sub'}
let apEntriesPending=false;
function apEntries(){
  if(ap.working){apEntriesPending=true;return}
  apEntriesPending=false;
  const entries=[],seen=new Set();
  for(const c of cores)if(c.id!==0&&c.main&&c.sys&&!seen.has(c.sys.toLowerCase())){seen.add(c.sys.toLowerCase());entries.push(c.sys)}
  for(const name of ['Continue','Save states','Settings'])if(!seen.has(name.toLowerCase()))entries.push(name);
  // Preserve an in-progress edit even if a core is changed in another tab.
  if(ap.entry&&!entries.includes(ap.entry))entries.push(ap.entry);
  const el=$('apEntry');if(JSON.stringify([...el.options].map(o=>o.value))===JSON.stringify(entries))return;
  el.replaceChildren(...entries.map(name=>new Option(name,name)));
  if(ap.entry)el.value=ap.entry;else apSelect();
  $('apFields').disabled=false;
}
function apSelect(){
  if(ap.dirty&&!confirm('Discard the picture changes that have not been saved?')){$('apEntry').value=ap.entry;$('apKind').value=ap.kind;return}
  ap.entry=$('apEntry').value;ap.kind=$('apKind').value;ap.file=null;ap.dirty=false;
  if(ap.bitmap)ap.bitmap.close();ap.bitmap=null;
  $('apFile').value='';$('apPreview').hidden=true;$('apControls').hidden=true;
  $('apSave').disabled=true;$('apDownload').disabled=true;
  $('apHelp').textContent=ap.kind==='background'?'Background: 1024 × 600. Dark images with detail toward the top and right work well behind the menu.':ap.kind==='logo'?'Logo: fits within 192 × 140 above the systems list. Use a transparent PNG or WebP.':'Title image: fits within 784 × 48 over the games. Use a wide, transparent image. Remove it to use the built-in text title.';
  apStatus('Choose an image, or load the current '+ap.kind+' for '+ap.entry+'.');
}
async function apWork(message,fn){
  if(ap.working)return;ap.working=true;$('apFields').disabled=true;apStatus(message);
  try{await fn()}catch(e){apStatus(e.message||String(e),true);log('Appearance: '+(e.message||e),'bad')}
  finally{
    ap.working=false;$('apFields').disabled=false;
    if(apEntriesPending)apEntries();
  }
}
function apShow(){
  const {w,h,rgba}=apPixels(ap.file,ap.kind),cv=$('apPreview');cv.width=w;cv.height=h;cv.hidden=false;
  cv.getContext('2d').putImageData(new ImageData(rgba,w,h),0,0);
  $('apSave').disabled=!ap.dirty;$('apDownload').disabled=false;
}
async function apRender(){
  if(!ap.bitmap)return;
  // Yield before CPU work so the status/disabled controls can paint.
  await new Promise(resolve=>setTimeout(resolve,0));
  const b=ap.bitmap,[w,h,iw,ih]=apDimensions(b.width,b.height,ap.kind),cv=document.createElement('canvas');cv.width=w;cv.height=h;
  const x=cv.getContext('2d');x.imageSmoothingQuality='high';
  if(ap.kind==='background'){
    x.fillStyle='#000';x.fillRect(0,0,w,h);
    x.drawImage(b,...apRect(b.width,b.height,w,h,$('apFit').value,+$('apX').value/100,+$('apY').value/100));
  }else x.drawImage(b,Math.floor((w-iw)/2),0,iw,ih);
  const px=x.getImageData(0,0,w,h).data,light=ap.kind==='background'?+$('apLight').value/100:1;
  if(light!==1)for(let i=0;i<px.length;i+=4)for(let k=0;k<3;k++)px[i+k]=Math.round(px[i+k]*light);
  const file=apEncode(px,w,h,ap.kind!=='background',ap.kind==='background');apValidate(file,ap.kind);
  ap.file=file;ap.dirty=true;apShow();$('apLightValue').value=Math.round(light*100)+'%';
  apStatus('Preview ready. Save to apply this '+ap.kind+' to '+ap.entry+'.');
}
async function apAdopt(file,dirty){
  apValidate(file,ap.kind);
  if(ap.bitmap)ap.bitmap.close();ap.bitmap=null;ap.file=file;ap.dirty=dirty;apShow();
  // A downloaded background can be adjusted again without finding the original.
  if(ap.kind==='background')ap.bitmap=await createImageBitmap($('apPreview'));
  $('apFit').value='cover';$('apX').value=$('apY').value=50;$('apLight').value=100;$('apLightValue').value='100%';
  $('apControls').hidden=ap.kind!=='background';
}
async function apConvert(){return apWork('Preparing preview…',apRender)}
async function apChoose(){
  const f=$('apFile').files[0];if(!f)return;
  return apWork('Preparing preview…',async()=>{
    if(f.size>32*1024*1024)throw new Error('Choose an image smaller than 32 MB.');
    if(/\.(tlb|json|txt)$/i.test(f.name)){
      const file=/\.(json|txt)$/i.test(f.name)?apRestore(await f.text(),ap.kind):new Uint8Array(await f.arrayBuffer());apValidate(file,ap.kind);
      await apAdopt(file,true);
      apStatus('Loader picture ready. Save to apply it.');return;
    }
    const bitmap=await createImageBitmap(f);
    if(bitmap.width*bitmap.height>64*1024*1024){bitmap.close();throw new Error('Choose an image with fewer than 64 million pixels.')}
    if(ap.bitmap)ap.bitmap.close();ap.bitmap=bitmap;
    $('apFit').value='cover';$('apX').value=$('apY').value=50;$('apLight').value=100;
    $('apControls').hidden=ap.kind!=='background';await apRender();
  });
}
async function apRequireMenu(){
  const j=await riJson('/api/menu');if(!j.active)throw new Error('Return to the tangLoader menu on the TV, then try again.');
}
async function apLoad(){
  if(ap.dirty&&!confirm('Discard the unsaved preview and read the picture from the loader?'))return;
  return apWork('Reading the current picture from the SD card…',async()=>{
    await apRequireMenu();
    const r=await fetch(riCard(apPath(ap.entry,ap.kind)));
    if(!r.ok){const j=await r.json();throw new Error(j.msg||'Could not read this picture.')}
    const file=new Uint8Array(await r.arrayBuffer());apValidate(file,ap.kind);
    await apAdopt(file,false);
    apStatus('Current '+ap.kind+' loaded. Download it to keep a backup, or choose a replacement image.');
  });
}
async function apSave(){
  if(!ap.file||!ap.dirty)return;
  return apWork('Saving '+ap.kind+' to the SD card… Please wait; a background can take about a minute.',async()=>{
    await apRequireMenu();apValidate(ap.file,ap.kind);
    await riJson(riCard(apPath(ap.entry,ap.kind)),{method:'POST',body:ap.file,headers:{'Content-Type':'application/octet-stream'}});
    ap.dirty=false;apShow();apStatus('Saved. Select '+ap.entry+' on the TV; the picture reloads automatically.');
  });
}
function apDownload(){
  if(!ap.file)return;
  // Self-contained backup: no extra card read. Browsers may require the user
  // to confirm downloads initiated by the board's local HTTP page.
  const a=document.createElement('a');
  a.href='data:text/plain;charset=utf-8,'+encodeURIComponent(apBackup(ap.file,ap.kind));
  a.download=apPath(ap.entry,ap.kind).split('/').pop().replace(/\.TLB$/i,'')+'.tangloader.txt';a.click();
}

async function apRemove(){
  if(!confirm('Remove the '+ap.kind+' for '+ap.entry+' from the loader? Load and download it first if you want a backup.'))return;
  return apWork('Removing picture…',async()=>{
    await apRequireMenu();await riJson(riCard(apPath(ap.entry,ap.kind)),{method:'DELETE'});
    ap.dirty=false;apSelect();apStatus('Removed. The loader will use '+(ap.kind==='background'?'the plain background.':'its text name.'));
  });
}
if(typeof window!=='undefined')window.addEventListener('beforeunload',e=>{if(ap.dirty||ap.working){e.preventDefault();e.returnValue=''}});
if(typeof module!=='undefined')module.exports={apPath,apRect,apDimensions,apEncode,apValidate,apPixels,apBackup,apRestore};
