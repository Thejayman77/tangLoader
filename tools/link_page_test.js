// Page logic for the JTAG connection section (main/web/index.html), run in
// node with tiny stand-ins (Codex review of 963bcec): a refresh between
// choosing a mode and saving keeps the choice; the events panel stays open;
// the badge is green only for a confirmed connection.
//   node tools/link_page_test.js
const fs = require('fs'), assert = require('assert');
const html = fs.readFileSync(__dirname + '/../main/web/index.html', 'utf8');
const js = [...html.matchAll(/<script[^>]*>([\s\S]*?)<\/script>/g)].map(m => m[1]).join('\n');
const pick = name => { const i = js.indexOf(name); assert(i >= 0, name); return i; };
// the link block: from LINK_NAMES to the end of setLink()
const a = pick('const LINK_NAMES='), b = js.indexOf('\n}', pick('async function setLink(')) + 2;
const badge = { textContent: '', className: '' };
let resp = null;
const env = { $: id => (id === 'linkbadge' ? badge : id === 'linkmode' ? { value: 'usb' } : null), esc: s => String(s), log() {}, refresh() {}, apiFetch: async () => ({ json: async () => resp }), confirm: () => true, setTimeout() {} };
const f = new Function(...Object.keys(env), js.slice(a, b) +
  '\nreturn {linkHtml,linkBadge,setLink,get pending(){return linkPending},set pending(v){linkPending=v},set evOpen(v){linkEventsOpen=v}};');
const L = f(...Object.values(env));
const usb = { mode: 'auto', saved: 'auto', active: 'usb', state: 'USB bridge ready', reason: '', hint: '', usb_up: true, events: 'x', direct: 'unverified' };
// choose usb, a refresh re-renders: the selector keeps "usb" and says it is not saved
L.pending = 'usb';
let h = L.linkHtml(usb);
assert(/<option value="usb" selected>/.test(h) && !/<option value="auto" selected>/.test(h) && /not saved yet/.test(h));
// once saved, the pending choice clears
L.linkHtml({ ...usb, saved: 'usb' }); assert(L.pending === null);
// events panel stays open across renders
L.evOpen = true; assert(/<details id="linkevents"[^>]* open/.test(L.linkHtml(usb)));
// badge: confirmed only
L.linkBadge(usb); assert(badge.textContent === 'USB JTAG' && /ok/.test(badge.className));
L.linkBadge({ ...usb, usb_up: false }); assert(/not connected/.test(badge.textContent) && /bad/.test(badge.className));
const dir = { ...usb, active: 'direct' };
L.linkBadge({ ...dir, direct: 'unverified' }); assert(/unverified/.test(badge.textContent) && !/ok/.test(badge.className));
L.linkBadge({ ...dir, direct: 'no_response' }); assert(/no FPGA response/.test(badge.textContent) && /bad/.test(badge.className));
L.linkBadge({ ...dir, direct: 'verified' }); assert(badge.textContent === 'Direct JTAG' && /ok/.test(badge.className));
// direct run: the USB instruction is shown; a seen bridge is labelled as such
h = L.linkHtml({ ...dir, direct: 'verified', bridge_offered: true });
assert(/connect it, select usb, then Save and restart/.test(h) && /USB bridge seen this boot/.test(h));
(async () => {
  // a failed save keeps the choice; a save whose restart was postponed clears it (Codex review of 6d95147)
  L.pending = 'usb'; resp = { ok: false, saved: false, msg: 'could not save the setting' };
  await L.setLink(false); assert(L.pending === 'usb');
  resp = { ok: false, saved: true, msg: 'Saved, but not restarted' };
  await L.setLink(true); assert(L.pending === null);
  L.linkBadge({ ...dir, direct: 'lines_busy' }); assert(/lines busy/.test(badge.textContent) && /bad/.test(badge.className));
  console.log('PASS: failed save keeps the choice, postponed restart clears it; lines busy is red');
})();
console.log('PASS: pending mode survives refresh, events panel stays open, badge green only when confirmed, USB instruction');
