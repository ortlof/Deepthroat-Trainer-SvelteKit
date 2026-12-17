/* A small in-process stand-in for the trainer device, for the local browser tests.
 *
 * It serves interface/build, implements the REST endpoints the pages use and a
 * WebSocket /ws/events that behaves like EventSocket: events go only to clients
 * subscribed to them, rssi is pushed twice a second and the trainer state on
 * change and once a second. No hardware, no network beyond loopback.
 */

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, '../..');

const CONTENT_TYPES = {
	'.html': 'text/html; charset=utf-8',
	'.js': 'text/javascript; charset=utf-8',
	'.css': 'text/css; charset=utf-8',
	'.json': 'application/json; charset=utf-8',
	'.png': 'image/png',
	'.svg': 'image/svg+xml',
	'.ico': 'image/x-icon',
	'.woff2': 'font/woff2'
};

const MODEL_NAMES = ['CaiXianlin', 'Petrainer', 'Petrainer 998DR', 'Wellturn T330', 'D80'];
const TOKEN =
	Buffer.from(JSON.stringify({ alg: 'none', typ: 'JWT' })).toString('base64url') +
	'.' +
	Buffer.from(JSON.stringify({ username: 'admin', admin: true })).toString('base64url') +
	'.dummy';

const FEATURES = {
	security: true,
	mqtt: false,
	ntp: true,
	upload_firmware: true,
	download_firmware: false,
	sleep: false,
	battery: false,
	analytics: false,
	coredump: true,
	event_use_json: true,
	ethernet: false,
	firmware_version: '0.58.1',
	firmware_name: 'DTT-Trainer',
	firmware_built_target: 'amoled-132'
};

function readBody(req) {
	return new Promise((resolve) => {
		let data = '';
		req.on('data', (chunk) => (data += chunk));
		req.on('end', () => resolve(data));
	});
}

function wsFrame(obj) {
	const payload = Buffer.from(JSON.stringify(obj));
	let header;
	if (payload.length < 126) {
		header = Buffer.from([0x81, payload.length]);
	} else if (payload.length < 65536) {
		header = Buffer.alloc(4);
		header[0] = 0x81;
		header[1] = 126;
		header.writeUInt16BE(payload.length, 2);
	} else {
		header = Buffer.alloc(10);
		header[0] = 0x81;
		header[1] = 127;
		header.writeBigUInt64BE(BigInt(payload.length), 2);
	}
	return Buffer.concat([header, payload]);
}

function parseWsFrames(client, buf, onSubscribe) {
	let offset = 0;
	while (buf.length - offset >= 2) {
		const b0 = buf[offset];
		const b1 = buf[offset + 1];
		const opcode = b0 & 0x0f;
		const masked = (b1 & 0x80) !== 0;
		let len = b1 & 0x7f;
		let pos = offset + 2;
		if (len === 126) {
			if (buf.length < pos + 2) break;
			len = buf.readUInt16BE(pos);
			pos += 2;
		} else if (len === 127) {
			if (buf.length < pos + 8) break;
			len = Number(buf.readBigUInt64BE(pos));
			pos += 8;
		}
		let mask = null;
		if (masked) {
			if (buf.length < pos + 4) break;
			mask = buf.subarray(pos, pos + 4);
			pos += 4;
		}
		if (buf.length < pos + len) break;
		const payload = Buffer.from(buf.subarray(pos, pos + len));
		if (mask) for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i % 4];
		offset = pos + len;
		if (opcode === 8) {
			client.socket.end();
			return;
		}
		if (opcode === 9) {
			client.socket.write(Buffer.concat([Buffer.from([0x8a, payload.length]), payload]));
		}
		if (opcode === 1) {
			try {
				const msg = JSON.parse(payload.toString('utf8'));
				if (msg.event === 'subscribe' || msg.event === 'unsubscribe') {
					const event = String(msg.data);
					if (msg.event === 'subscribe') {
						const added = !client.events.has(event);
						client.events.add(event);
						if (added && onSubscribe) onSubscribe(event);
					} else {
						client.events.delete(event);
					}
				}
			} catch {
				/* ignore malformed frames */
			}
		}
	}
	return buf.subarray(offset);
}

export async function startMockDevice({ port = 0, repo = REPO } = {}) {
	const build = path.join(repo, 'interface/build');
	const schema = JSON.parse(fs.readFileSync(path.join(repo, 'schema/trainer.json'), 'utf8'));
	const state = {};
	for (const [k, v] of Object.entries(schema.state)) state[k] = v.default;
	const settings = {};
	for (const [k, v] of Object.entries(schema.settings)) settings[k] = v.default;

	Object.assign(state, {
		sensor_present: true,
		sensor_model_id: 0xebaa,
		sensor_model: 'VL53L4CD',
		sensor_mode: 'ranging',
		sensor_status: 0,
		sensor_status_text: 'ok',
		range_mm: 88,
		sensor_good: 4210,
		sensor_bad: 7,
		depth_mm: 62,
		depth_raw_mm: 64.5,
		peak_mm: 85,
		gauge: 62 / 145,
		level: 2,
		level_name: 'Getting deeper',
		goal_mm: 60,
		goal_limit_mm: 80,
		in_zone: true,
		hold_progress: 0.42,
		hold_seconds_held: 1.3,
		hold_seconds_needed: 3,
		rep_count: 5,
		rep_target: 10,
		reps_left: 5,
		last_session_peak_mm: 112,
		last_session_avg_mm: 71,
		last_session_seconds: 132,
		last_session_holds: 4,
		last_session_at: 1765900000,
		display_present: true,
		display_frames: 12345,
		touch_present: true,
		touch_presses: 7,
		touch_chip_id: 0xb7,
		battery_v: 4.12,
		battery_known: true,
		goal_level: 2
	});
	settings.shock_enabled = false;
	settings.shock_model = 1;
	settings.shock_id = 1;
	settings.shock_channel = 0;

	let shockFrames = 4;
	const shockRejects = 1;
	const requests = [];
	const clients = new Set();

	const shockStatus = () => ({
		enabled: !!settings.shock_enabled,
		model: MODEL_NAMES[Number(settings.shock_model)] ?? 'Petrainer',
		id: Number(settings.shock_id),
		channel: Number(settings.shock_channel),
		max_intensity: Number(settings.shock_max_intensity),
		max_duration_ms: Number(settings.shock_max_duration_ms),
		min_gap_ms: Number(settings.shock_min_gap_ms),
		pin: 2,
		ready: true,
		active: false,
		frames: shockFrames,
		rejects: shockRejects,
		last_reason: ''
	});

	function send(client, event, data) {
		try {
			client.socket.write(wsFrame({ event, data }));
		} catch {
			/* client went away */
		}
	}

	function broadcast(event, data) {
		for (const client of clients) {
			if (client.events.has(event)) send(client, event, data);
		}
	}

	function applyCommand(patch) {
		for (const key of Object.keys(patch)) {
			if (!(key in schema.commands)) continue;
			const value = patch[key];
			switch (key) {
				case 'session_start':
					if (value) {
						state.session_active = true;
						state.session_seconds = 0.4;
						state.session_avg_mm = state.depth_mm;
						state.session_holds = 0;
						state.notice = '';
					}
					break;
				case 'session_stop':
					if (value) {
						state.session_active = false;
						state.last_session_peak_mm = state.peak_mm;
						state.last_session_avg_mm = state.session_avg_mm || state.depth_mm;
						state.last_session_seconds = state.session_seconds || 12;
						state.last_session_holds = state.session_holds;
					}
					break;
				case 'zero':
					if (value) state.notice = 'zero set';
					break;
				case 'reset_peak':
					if (value) state.peak_mm = 0;
					break;
				case 'goal_level': {
					const level = Math.max(0, Math.min(10, Number(value) || 0));
					state.goal_level = level;
					state.level = level;
					if (level === 0) {
						state.goal_mm = 0;
						state.goal_limit_mm = 0;
						state.level_name = 'Free play';
						state.in_zone = false;
					} else {
						state.goal_mm = Number(settings[`level${level}_mm`] ?? 0);
						state.goal_limit_mm = Number(settings[`level${level}_max_mm`] ?? 0);
						state.level_name = 'Level ' + level;
						state.in_zone = state.depth_mm >= state.goal_mm && state.depth_mm <= state.goal_limit_mm;
					}
					break;
				}
				case 'display_on':
					state.display_on = !!value;
					state.display_on_state = !!value;
					break;
				case 'menu_open':
					state.menu_open = !!value;
					break;
				case 'fx':
					if (value) state.notice = value === 2 ? 'praise ' + (patch.fx_text || '') : 'rep ' + (patch.fx_count || '');
					break;
				default:
					break;
			}
		}
		state.session_start = false;
		state.session_stop = false;
		state.zero = false;
		state.reset_peak = false;
		state.menu_press = -1;
		state.fx = 0;
	}

	function applySettings(patch) {
		for (const key of Object.keys(patch)) {
			if (!(key in schema.settings)) continue;
			const current = settings[key];
			const next = patch[key];
			if (typeof current === 'number') settings[key] = Number(next) || 0;
			else if (typeof current === 'boolean') settings[key] = !!next;
			else settings[key] = String(next);
		}
		settings.level_count = Math.max(1, Math.min(10, Math.round(settings.level_count)));
		state.units = settings.units;
		state.reference_mm = settings.reference_mm;
		state.auto_advance = settings.auto_advance;
		broadcast('trainer', state);
	}

	const server = http.createServer(async (req, res) => {
		const url = new URL(req.url, 'http://127.0.0.1');
		const pathname = url.pathname;
		const bodyText = await readBody(req);
		const record = (status) =>
			requests.push({ method: req.method, path: pathname, auth: req.headers.authorization || '', body: bodyText, status });
		const json = (status, obj) => {
			record(status);
			res.writeHead(status, { 'Content-Type': 'application/json' });
			res.end(JSON.stringify(obj));
		};
		const text = (status, type, body) => {
			record(status);
			res.writeHead(status, { 'Content-Type': type });
			res.end(body);
		};

		if (pathname === '/rest/features' && req.method === 'GET') return json(200, FEATURES);
		if (pathname === '/__requests' && req.method === 'GET') {
			res.writeHead(200, { 'Content-Type': 'application/json' });
			return res.end(JSON.stringify(requests));
		}
		if (pathname === '/rest/signIn' && req.method === 'POST') {
			let creds = {};
			try {
				creds = JSON.parse(bodyText || '{}');
			} catch {
				/* bad json */
			}
			if (creds.username === 'admin' && creds.password === 'admin') return json(200, { access_token: TOKEN });
			return json(401, { error: 'bad credentials' });
		}
		if (pathname.startsWith('/rest/')) {
			if (!(req.headers.authorization || '').startsWith('Bearer ')) {
				record(401);
				res.writeHead(401, { 'Content-Type': 'application/json' });
				return res.end('{"error":"Unauthorized"}');
			}
			if (pathname === '/rest/verifyAuthorization' && req.method === 'GET') return json(200, { username: 'admin' });
			if (pathname === '/rest/trainerState' && req.method === 'GET') return json(200, state);
			if (pathname === '/rest/trainerState' && req.method === 'POST') {
				let patch = {};
				try {
					patch = JSON.parse(bodyText || '{}');
				} catch {
					/* bad json */
				}
				applyCommand(patch);
				json(200, state);
				broadcast('trainer', state);
				return;
			}
			if (pathname === '/rest/trainerSettings' && req.method === 'GET') return json(200, settings);
			if (pathname === '/rest/trainerSettings' && req.method === 'POST') {
				let patch = {};
				try {
					patch = JSON.parse(bodyText || '{}');
				} catch {
					/* bad json */
				}
				applySettings(patch);
				return json(200, settings);
			}
			if (pathname === '/rest/shock' && req.method === 'GET') return json(200, shockStatus());
			if (pathname === '/rest/shock/fire' && req.method === 'POST') {
				if (!settings.shock_enabled) return json(409, { error: 'shock output is disabled', status: 409 });
				shockFrames++;
				return json(200, { queued: true });
			}
			if (pathname === '/rest/shock/stop' && req.method === 'POST') {
				settings.shock_enabled = false;
				return json(200, { stop_requested: true });
			}
			return text(404, 'text/plain', 'unknown endpoint');
		}

		let rel = decodeURIComponent(pathname).replace(/^\/+/, '') || 'index.html';
		let file = path.join(build, rel);
		if (!file.startsWith(build)) return text(403, 'text/plain', 'forbidden');
		if (!fs.existsSync(file) || fs.statSync(file).isDirectory()) file = path.join(build, 'index.html');
		const data = fs.readFileSync(file);
		res.writeHead(200, { 'Content-Type': CONTENT_TYPES[path.extname(file)] ?? 'application/octet-stream' });
		res.end(data);
	});

	server.on('upgrade', (req, socket) => {
		if (!req.url.startsWith('/ws/events')) {
			socket.destroy();
			return;
		}
		const accept = crypto
			.createHash('sha1')
			.update(req.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11')
			.digest('base64');
		socket.write(
			'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n' +
				`Sec-WebSocket-Accept: ${accept}\r\n\r\n`
		);
		const client = { socket, events: new Set() };
		clients.add(client);
		let buf = Buffer.alloc(0);
		socket.on('data', (chunk) => {
			buf = Buffer.concat([buf, chunk]);
			buf =
				parseWsFrames(client, buf, (event) => {
					if (event === 'rssi') send(client, 'rssi', { rssi: -67, ssid: 'BenchNet' });
					if (event === 'trainer') send(client, 'trainer', state);
				}) || Buffer.alloc(0);
		});
		const cleanup = () => clients.delete(client);
		socket.on('close', cleanup);
		socket.on('error', cleanup);
	});

	const tick = setInterval(() => {
		for (const client of clients) {
			if (client.events.has('rssi')) send(client, 'rssi', { rssi: -67, ssid: 'BenchNet' });
			if (client.events.has('trainer')) send(client, 'trainer', state);
		}
	}, 500);

	await new Promise((resolve) => server.listen(port, '127.0.0.1', resolve));
	return {
		port: server.address().port,
		requests,
		close() {
			clearInterval(tick);
			for (const client of clients) client.socket.destroy();
			server.closeAllConnections?.();
			server.close();
		}
	};
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
	const device = await startMockDevice({ port: Number(process.env.PORT || 8095) });
	console.log(`mock DTT device on http://127.0.0.1:${device.port}`);
}
