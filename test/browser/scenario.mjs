/* Browser-check scenario for the local UI tests.
 *
 * The page-side helpers record checks in window.__checks; every eval returns a
 * small report that test/browser/run.mjs requires to have no failed checks.
 */
export function buildScenario() {
	const actions = [];
	const wait = (ms) => actions.push({ type: 'wait', ms });
	const shot = (name, full = false) => actions.push({ type: 'shot', name, ...(full ? { full: true } : {}) });
	const ev = (label, js) => actions.push({ type: 'eval', label, js });

	wait(1800);
	ev(
		'install helpers',
		`
window.__checks = [];
window.t = {
  norm: (s) => (s || '').replace(/\\s+/g, ' ').trim(),
  buttons() { return [...document.querySelectorAll('button')]; },
  clickText(text) {
    const want = text.toLowerCase();
    let b = this.buttons().find((x) => this.norm(x.innerText).toLowerCase() === want);
    if (!b) b = this.buttons().find((x) => this.norm(x.innerText).toLowerCase().includes(want));
    if (!b) throw new Error('button not found: ' + text + ' have: ' + this.buttons().map((x) => this.norm(x.innerText)).join(' | '));
    if (b.disabled) throw new Error('button disabled: ' + text);
    b.click();
    return this.norm(b.innerText);
  },
  clickSel(sel) {
    const el = document.querySelector(sel);
    if (!el) throw new Error('no element ' + sel);
    if (el.disabled) throw new Error('element disabled ' + sel);
    el.click();
    return true;
  },
  set(sel, value, events = ['input', 'change']) {
    const el = document.querySelector(sel);
    if (!el) throw new Error('no element ' + sel);
    const proto = Object.getPrototypeOf(el);
    const desc = Object.getOwnPropertyDescriptor(proto, 'value');
    if (desc && desc.set) desc.set.call(el, String(value));
    else el.value = String(value);
    for (const ev of events) el.dispatchEvent(new Event(ev, { bubbles: true }));
    return el.value;
  },
  body() { return this.norm(document.body.innerText); },
  check(name, cond, detail = '') {
    window.__checks.push({ name, ok: !!cond, detail: String(detail) });
  },
  report() {
    const c = window.__checks;
    window.__checks = [];
    return { total: c.length, passed: c.filter((x) => x.ok).length, failed: c.filter((x) => !x.ok) };
  },
  async requests() {
    const r = await fetch('/__requests');
    return await r.json();
  },
  async last(path, method) {
    const reqs = await this.requests();
    return reqs.filter((r) => r.path === path && (!method || r.method === method)).slice(-1)[0] || null;
  },
  statsOverflow() {
    const bad = [];
    for (const stats of document.querySelectorAll('.stats')) {
      const r = stats.getBoundingClientRect();
      for (const st of stats.querySelectorAll(':scope > .stat')) {
        for (const ch of st.querySelectorAll('.stat-title,.stat-value,.stat-desc')) {
          const cr = ch.getBoundingClientRect();
          if (cr.right > r.right + 0.5 || cr.left < r.left - 0.5) {
            bad.push((ch.className || '') + ': ' + ch.innerText.slice(0, 30));
          }
        }
      }
    }
    return bad;
  },
  async wait(ms) { return new Promise((r) => setTimeout(r, ms)); }
};
return 'helpers installed';
`
	);

	// Login: wrong password first, then the real admin/admin.
	ev(
		'login wrong password',
		`
t.set('#user', 'admin');
t.set('#pwd', 'wrong');
t.clickText('Login');
await t.wait(450);
const toast = document.querySelector('.toast .alert');
t.check('wrong password shows error toast', !!toast && t.norm(toast.innerText).includes('Wrong Username or Password'), toast ? t.norm(toast.innerText) : 'no toast');
t.check('still on login', document.querySelector('#user') !== null);
return t.report();
`
	);
	ev(
		'login admin/admin',
		`
t.set('#user', 'admin');
t.set('#pwd', 'admin');
t.clickText('Login');
await t.wait(1500);
t.check('landed on /trainer', location.pathname === '/trainer', location.pathname);
t.check('login form gone', document.querySelector('#user') === null);
const body = t.body();
t.check('trainer heading visible', body.includes('Trainer'));
t.check('live readout 62 mm', body.includes('62'), body.slice(0, 300));
t.check('sensor model shown', body.includes('VL53L4CD'));
t.check('range shown', body.includes('88 mm'));
t.check('peak shown', body.includes('85 mm'));
t.check('last session shown', body.includes('2:12') && body.includes('4 holds'));
t.check('reps shown', body.includes('10 in the set, 5 left'));
t.check('goal select starts at level 2', document.querySelector('#goal')?.value === '2', document.querySelector('#goal')?.value);
t.check('goal label matches level 2', body.includes('Hold 3.0 s between 60 and 80 mm: 42 %'));
t.check('in-goal text shown', body.includes('1.3 s in the goal'));
t.check('no horizontal overflow', document.documentElement.scrollWidth <= window.innerWidth + 1, document.documentElement.scrollWidth + ' vs ' + window.innerWidth);
const bad = t.statsOverflow();
t.check('trainer stats do not overlap', bad.length === 0, bad.join(' | '));
return t.report();
`
	);
	wait(500);
	shot('trainer-top');

	ev(
		'trainer controls present',
		`
t.check('start button enabled', t.buttons().find((x) => t.norm(x.innerText) === 'Start session')?.disabled === false);
t.check('stop button disabled', t.buttons().find((x) => t.norm(x.innerText) === 'Stop session')?.disabled === true);
t.check('display card collapsed', document.querySelector('#brightness') === null);
return t.report();
`
	);

	ev(
		'start session',
		`
t.clickText('Start session');
await t.wait(500);
t.check('start disabled while running', t.buttons().find((x) => t.norm(x.innerText) === 'Start session')?.disabled === true);
t.check('stop enabled while running', t.buttons().find((x) => t.norm(x.innerText) === 'Stop session')?.disabled === false);
t.check('stat switches to Session/live', t.body().includes('live'));
return t.report();
`
	);
	ev(
		'stop session',
		`
t.clickText('Stop session');
await t.wait(500);
t.check('start enabled again', t.buttons().find((x) => t.norm(x.innerText) === 'Start session')?.disabled === false);
t.check('stop disabled again', t.buttons().find((x) => t.norm(x.innerText) === 'Stop session')?.disabled === true);
return t.report();
`
	);

	ev(
		'goal and commands',
		`
t.set('#goal', '3');
await t.wait(500);
t.check('goal select reads 3', document.querySelector('#goal')?.value === '3');
t.check('goal label follows level 3', t.body().includes('Hold 3.0 s between 80 and 100 mm'), t.body().slice(0, 400));
t.clickText('Zero here');
await t.wait(450);
t.check('notice appears after zero', t.body().includes('zero set'));
t.clickText('Clear peak');
await t.wait(450);
t.check('peak display clears', t.body().includes('Peak 0 mm'), t.body().slice(0, 400));
return t.report();
`
	);

	ev(
		'expand display and sensor cards',
		`
for (const title of ['Display', 'Sensor and board']) {
  const card = [...document.querySelectorAll('.rounded-box')].find((c) =>
    [...c.querySelectorAll('span')].some((s) => t.norm(s.innerText) === title)
  );
  if (!card) throw new Error(title + ' card not found');
  card.querySelector('button')?.click();
}
await t.wait(500);
t.check('display card opens', document.querySelector('#brightness') !== null);
const bad = t.statsOverflow();
t.check('sensor stats do not overlap', bad.length === 0, bad.join(' | '));
return t.report();
`
	);
	ev(
		'brightness and panel on',
		`
t.set('#brightness', '55');
await t.wait(500);
t.check('brightness label updates', t.body().includes('Brightness (55 %)'), t.body().slice(0, 500));
t.clickSel('#displayon');
await t.wait(450);
t.check('panel toggle turns off', document.querySelector('#displayon')?.checked === false);
t.clickSel('#displayon');
await t.wait(450);
t.check('panel toggle turns back on', document.querySelector('#displayon')?.checked === true);
const post = await t.last('/rest/trainerSettings', 'POST');
t.check('brightness saved with value 55', !!post && post.body.includes('"display_brightness":55'), post?.body);
return t.report();
`
	);

	ev(
		'open game',
		`
document.querySelector('a[href="/game"]').click();
await t.wait(1300);
t.check('on /game', location.pathname === '/game', location.pathname);
const body = t.body();
t.check('game shock heading', body.includes('The shock output'));
t.check('panic button present', t.buttons().some((x) => t.norm(x.innerText) === 'DISABLE ALL SHOCKS'));
t.check('panic button not disabled', t.buttons().find((x) => t.norm(x.innerText) === 'DISABLE ALL SHOCKS')?.disabled === false);
t.check('shock off by default', body.includes('Off. Nothing is transmitted.'));
t.check('shock model select value', document.querySelector('#shockmodel')?.value === '1', document.querySelector('#shockmodel')?.value);
t.check('shock id input value', document.querySelector('#shockid')?.value === '1', document.querySelector('#shockid')?.value);
t.check('shock channel value', document.querySelector('#shockchannel')?.value === '0', document.querySelector('#shockchannel')?.value);
t.check('shock caps shown', body.includes('30 %') && body.includes('2000 ms') && body.includes('500 ms'));
t.check('test shot disabled while off', t.buttons().find((x) => t.norm(x.innerText) === 'Test shot')?.disabled === true);
t.check('game page no horizontal overflow', document.documentElement.scrollWidth <= window.innerWidth + 1, document.documentElement.scrollWidth + ' vs ' + window.innerWidth);
return t.report();
`
	);

	ev(
		'enable shocks',
		`
t.clickSel('#shockenabled');
await t.wait(700);
t.check('enable checkbox is on', document.querySelector('#shockenabled')?.checked === true);
t.check('armed line shows model and caps', t.body().includes('Armed: Petrainer, at most 30 % for 2000 ms, one command every 500 ms.'), t.body().slice(0, 700));
t.check('test shot enabled while armed', t.buttons().find((x) => t.norm(x.innerText) === 'Test shot')?.disabled === false);
const post = await t.last('/rest/trainerSettings', 'POST');
t.check('enable posted shock_enabled true', !!post && post.body.includes('"shock_enabled":true'), post?.body);
return t.report();
`
	);
	shot('game-shock-armed');

	ev(
		'test shot two click',
		`
t.clickText('Test shot');
await t.wait(350);
t.check('first click only arms', t.buttons().some((x) => t.norm(x.innerText) === 'CLICK AGAIN TO SEND'), t.buttons().map((x) => t.norm(x.innerText)).join('|'));
const before = (await t.requests()).filter((r) => r.path === '/rest/shock/fire').length;
t.check('no fire sent on first click', before === 0, String(before));
t.clickText('CLICK AGAIN TO SEND');
await t.wait(650);
const reqs = await t.requests();
const fire = reqs.filter((r) => r.path === '/rest/shock/fire').slice(-1)[0];
t.check('fire request sent once', reqs.filter((r) => r.path === '/rest/shock/fire').length === 1, String(reqs.filter((r) => r.path === '/rest/shock/fire').length));
t.check('fire payload is 30% for 300 ms', !!fire && fire.body === '{"type":"shock","intensity":30,"duration_ms":300}', fire?.body);
t.check('fire accepted', fire?.status === 200, String(fire?.status));
t.check('test shot toast appears', t.body().includes('Test shot sent'), t.body().slice(-250));
t.check('button back to Test shot', t.buttons().some((x) => t.norm(x.innerText) === 'Test shot'));
return t.report();
`
	);

	ev(
		'panic button',
		`
t.clickText('DISABLE ALL SHOCKS');
await t.wait(1000);
t.check('checkbox turns off', document.querySelector('#shockenabled')?.checked === false);
t.check('status returns to Off', t.body().includes('Off. Nothing is transmitted.'));
t.check('panic button still enabled', t.buttons().find((x) => t.norm(x.innerText) === 'DISABLE ALL SHOCKS')?.disabled === false);
t.check('stop toast appears', t.body().includes('Stop requested; output disabled'), t.body().slice(-300));
const reqs = await t.requests();
const stop = reqs.filter((r) => r.path === '/rest/shock/stop').slice(-1)[0];
t.check('stop endpoint called', !!stop && stop.status === 200, stop ? stop.method + ' ' + stop.status : 'none');
const save = reqs.filter((r) => r.path === '/rest/trainerSettings' && r.method === 'POST').slice(-1)[0];
t.check('disable persisted shock_enabled false', !!save && save.body.includes('"shock_enabled":false'), save?.body);
t.check('frames counted after test shot', t.body().includes('5 frames sent, 1 refused.'), t.body().slice(-500));
return t.report();
`
	);

	ev(
		'shock settings save',
		`
t.set('#shockmodel', '2');
await t.wait(650);
let reqs = await t.requests();
let save = reqs.filter((r) => r.path === '/rest/trainerSettings' && r.method === 'POST').slice(-1)[0];
t.check('shock model saved as 2', !!save && save.body.includes('"shock_model":2'), save?.body);
t.set('#shockid', '7');
await t.wait(650);
reqs = await t.requests();
save = reqs.filter((r) => r.path === '/rest/trainerSettings' && r.method === 'POST').slice(-1)[0];
t.check('receiver id saved as 7', !!save && save.body.includes('"shock_id":7'), save?.body);
return t.report();
`
	);

	ev(
		'ladder and gameplay',
		`
t.set('#playmode', '1');
await t.wait(500);
const reqs = await t.requests();
const modeSave = reqs.filter((r) => r.path === '/rest/trainerSettings' && r.method === 'POST').slice(-1)[0];
t.check('play mode saved as 1', !!modeSave && modeSave.body.includes('"play_mode":1'), modeSave?.body);
const svg = [...document.querySelectorAll('svg')].find((s) => s.querySelectorAll('text').length > 3);
if (!svg) throw new Error('ladder svg not found');
const sr = svg.getBoundingClientRect();
const clipped = [...svg.querySelectorAll('text')].filter((tx) => {
  const r = tx.getBoundingClientRect();
  return r.right > sr.right + 0.5 || r.left < sr.left - 0.5;
});
t.check('ladder labels fit inside the chart', clipped.length === 0, clipped.map((x) => x.textContent.trim()).join(','));
return t.report();
`
	);

	ev(
		'ladder builder',
		`
const el = document.querySelector('#ladderWidth');
if (!el) throw new Error('ladder builder missing');
el.scrollIntoView();
await t.wait(300);
const build = t.buttons().find((x) => t.norm(x.innerText) === 'BUILD LADDER');
if (!build || build.disabled) throw new Error('build ladder button missing/disabled');
build.click();
await t.wait(700);
// The mock keeps the settings shape; the level count is edited through #count.
const count = document.querySelector('#count');
t.set('#count', '7');
await t.wait(600);
const reqs = await t.requests();
const save = reqs.filter((r) => r.path === '/rest/trainerSettings' && r.method === 'POST').slice(-1)[0];
t.check('level count saved as 7', !!save && save.body.includes('"level_count":7'), save?.body);
return t.report();
`
	);
	shot('game-ladder');

	ev(
		'open setup',
		`
document.querySelector('a[href="/setup"]').click();
await t.wait(1300);
t.check('on /setup', location.pathname === '/setup', location.pathname);
const body = t.body();
t.check('calibration heading', body.includes('Calibration'));
t.check('panel animations heading', body.includes('Panel animations'));
t.check('panel colours heading', body.includes('Panel colours'));
t.check('setup shock heading', body.includes('The 433 MHz output'));
t.check('reference slider loaded', document.querySelector('#reference')?.value === '150', document.querySelector('#reference')?.value);
t.check('max depth loaded', document.querySelector('#maxdepth')?.value === '145', document.querySelector('#maxdepth')?.value);
t.check('units loaded', document.querySelector('#units')?.value === '0', document.querySelector('#units')?.value);
t.check('setup shock off line', body.includes('Off. Nothing is transmitted.'));
t.check('setup shock frame count', body.includes('5 frames sent, 1 refused.'), body.slice(-600));
t.check('setup panic button enabled', t.buttons().find((x) => t.norm(x.innerText) === 'DISABLE ALL SHOCKS')?.disabled === false);
t.check('setup no horizontal overflow', document.documentElement.scrollWidth <= window.innerWidth + 1, document.documentElement.scrollWidth + ' vs ' + window.innerWidth);
return t.report();
`
	);
	shot('setup-full', true);

	ev(
		'setup interactions',
		`
t.set('#units', '1');
await t.wait(550);
let reqs = await t.requests();
let save = reqs.filter((r) => r.path === '/rest/trainerSettings' && r.method === 'POST').slice(-1)[0];
t.check('units saved as cm', !!save && save.body.includes('"units":1'), save?.body);
t.clickText('DISABLE ALL SHOCKS');
await t.wait(800);
t.check('setup panic toast', t.body().includes('Stop requested; output disabled'), t.body().slice(-300));
reqs = await t.requests();
t.check('setup panic called stop', reqs.some((r) => r.path === '/rest/shock/stop' && r.status === 200));
return t.report();
`
	);

	ev(
		'back to trainer',
		`
document.querySelector('a[href="/trainer"]').click();
await t.wait(1200);
t.check('back on /trainer', location.pathname === '/trainer', location.pathname);
const body = t.body();
t.check('units setting shows cm on trainer', body.includes('6.2') && body.includes('cm'), body.slice(0, 250));
t.check('trainer page no horizontal overflow', document.documentElement.scrollWidth <= window.innerWidth + 1, document.documentElement.scrollWidth + ' vs ' + window.innerWidth);
return t.report();
`
	);

	ev(
		'request summary',
		`
const reqs = await t.requests();
const unexpected = reqs.filter((r) => {
  if (r.status < 400) return false;
  if (r.path === '/rest/signIn' && r.status === 401) return false;
  return true;
});
t.check('only the wrong-password 401 was rejected', unexpected.length === 0, unexpected.map((r) => r.method + ' ' + r.path + ' ' + r.status).join(','));
const unauth = reqs.filter((r) => r.path.startsWith('/rest/') && !['/rest/features', '/rest/signIn'].includes(r.path) && !r.auth.startsWith('Bearer '));
t.check('all authenticated calls carried a bearer token', unauth.length === 0, String(unauth.length));
return t.report();
`
	);

	return actions;
}
