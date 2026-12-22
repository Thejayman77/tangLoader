// Run with node tools/controller_page_test.js
const assert = require('node:assert/strict');
const html = require('node:fs').readFileSync(__dirname + '/../main/web/index.html','utf8');
const code = html.slice(html.indexOf('let usbEdit='),html.indexOf('let hostEdited='));
const ui = {usbinfo:{}, usbroles:{}};
let approved=false, requests=[];
const pad={name:'P1 <Shield>', key:'0-09557214-00', player:1, layout:'Custom', reset:true};
const response={state:'ready', control:true, pads:[pad], reports:82, errors:0, watchdog:0};
const env={
  $:id=>ui[id], confirm:()=>approved, log(){},
  esc:s=>String(s).replaceAll('<','&lt;'),
  fetch:async()=>({json:async()=>response}),
  apiFetch:async(url,opts)=>{requests.push([url,opts.method]);return {json:async()=>({ok:true})}}
};
const {usbShow,resetPad}=new Function(...Object.keys(env),code+';return {usbShow,resetPad}')( ...Object.values(env));
usbShow(response);
assert.match(ui.usbinfo.innerHTML,/P1 &lt;Shield>/);
assert.match(ui.usbinfo.innerHTML,/Reset to basics/);
assert.match(ui.usbinfo.innerHTML,/USB reports 82/);
usbShow({...response,pads:[{...pad,layout:'Core override',reset:false}]});
assert.doesNotMatch(ui.usbinfo.innerHTML,/data-pad/);
usbShow({...response,pads:[],devices:[{name:'Dual',vid:1,pid:2,adv:6,active:6,roles:7}]});
assert.match(ui.usbroles.innerHTML,/Keyboard only/);
const button={dataset:{pad:pad.key},closest:()=>({querySelector:()=>({textContent:pad.name})})};
(async()=>{
  await resetPad(button);
  assert.equal(requests.length,0);
  approved=true;
  await resetPad(button);
  assert.deepEqual(requests,[['/api/usb?reset='+pad.key,'POST']]);
  assert.equal(button.disabled,false);
  console.log('PASS gamepad display, alternate protection, receiver roles and confirmed reset');
})().catch(e=>{console.error(e);process.exitCode=1});
