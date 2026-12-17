#!/usr/bin/env node
/* Local browser checks for the web UI (macOS WKWebView; not part of CI).
 *
 * Usage: test/browser/run.sh
 *
 * The runner starts the mock device, drives a real WebKit view at phone and
 * desktop sizes, and fails on a failed page assertion, a console error, a failed
 * request or a dropped WebSocket.
 */

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { startMockDevice } from './mock-device.mjs';
import { buildScenario } from './scenario.mjs';

const driver = process.argv[2];
if (!driver) {
	console.error('usage: node test/browser/run.mjs <browser-driver>');
	process.exit(2);
}
const repo = path.resolve(import.meta.dirname, '../..');
if (!fs.existsSync(path.join(repo, 'interface/build/index.html'))) {
	console.error('interface/build is missing: run npm run build in interface/ first');
	process.exit(2);
}

const VIEWPORTS = [
	{ name: 'mobile', width: 390, height: 844 },
	{ name: 'desktop', width: 1280, height: 900 }
];

function runDriver(args) {
	return new Promise((resolve, reject) => {
		const child = spawn(driver, args, { stdio: ['ignore', 'pipe', 'pipe'] });
		let stdout = '';
		let stderr = '';
		const timer = setTimeout(() => {
			child.kill('SIGKILL');
			reject(new Error('browser driver timed out'));
		}, 120_000);
		child.stdout.on('data', (chunk) => (stdout += chunk));
		child.stderr.on('data', (chunk) => (stderr += chunk));
		child.on('error', (error) => {
			clearTimeout(timer);
			reject(error);
		});
		child.on('close', (code) => {
			clearTimeout(timer);
			resolve({ code, stdout, stderr });
		});
	});
}

async function runViewport(viewport) {
	const device = await startMockDevice({ repo });
	const outDir = fs.mkdtempSync(path.join(os.tmpdir(), `dtt-browser-${viewport.name}-`));
	const actionsPath = path.join(outDir, 'actions.json');
	const actions = buildScenario();
	fs.writeFileSync(actionsPath, JSON.stringify(actions));
	let failed = false;
	let checks = 0;
	try {
		const result = await runDriver([
			`http://127.0.0.1:${device.port}/`,
			String(viewport.width),
			String(viewport.height),
			actionsPath,
			outDir
		]);
		const problems = [];
		const evalActions = actions.filter((a) => a.type === 'eval').length;
		const evalLines = result.stdout.split(/\r?\n/).filter((line) => line.startsWith('EVAL ['));
		if (result.code !== 0) problems.push(`driver exited with ${result.code}`);
		for (const bad of ['EVAL ERROR', 'SHOT ERROR', 'GLOBAL TIMEOUT', 'NAV FAIL', 'PROV NAV FAIL']) {
			if (result.stdout.includes(bad)) problems.push(`driver reported ${bad}`);
		}
		if (evalLines.length !== evalActions) {
			problems.push(`expected ${evalActions} evals, got ${evalLines.length}`);
		}
		for (const line of evalLines) {
			const label = line.match(/^EVAL \[(.*?)\]: /)?.[1] ?? '?';
			const json = line.slice(line.indexOf(']: ') + 3);
			let report;
			try {
				report = JSON.parse(json);
			} catch {
				continue; // plain string results such as "helpers installed"
			}
			if (!report || typeof report !== 'object' || !Array.isArray(report.failed)) continue;
			checks += report.total;
			if (report.failed.length) {
				problems.push(`[${label}] ` + report.failed.map((f) => `${f.name}: ${f.detail}`).join('; '));
			}
		}

		const eventsPath = path.join(outDir, 'events.json');
		if (!fs.existsSync(eventsPath)) {
			problems.push('the driver produced no event log');
		} else {
			const events = JSON.parse(fs.readFileSync(eventsPath, 'utf8'));
			for (const event of events) {
				if (event.kind === 'console' && (event.level === 'error' || event.level === 'warning')) {
					problems.push(`console ${event.level}: ${event.text}`);
				}
				if (['error', 'unhandledrejection', 'fetch-error'].includes(event.kind)) {
					problems.push(`${event.kind}: ${event.text ?? event.url}`);
				}
				if (event.kind === 'fetch' && event.status >= 400) {
					const allowed = event.url === '/rest/signIn' && event.status === 401;
					if (!allowed) problems.push(`fetch ${event.method} ${event.url} -> ${event.status}`);
				}
				if (event.kind === 'ws' && event.text !== 'open') {
					problems.push(`websocket ${event.text}`);
				}
			}
			const wsOpens = events.filter((e) => e.kind === 'ws' && e.text === 'open').length;
			if (wsOpens !== 1) problems.push(`expected one WebSocket open, got ${wsOpens}`);
		}

		if (problems.length) {
			failed = true;
			console.error(`FAIL ${viewport.name} (${viewport.width}x${viewport.height})`);
			for (const problem of problems) console.error('  ' + problem);
			console.error(`  kept ${outDir}`);
		} else {
			console.log(`PASS ${viewport.name} (${viewport.width}x${viewport.height}): ${checks} checks`);
		}
		if (result.stderr && failed) {
			const tail = result.stderr.trim().split(/\r?\n/).slice(-15).join('\n');
			if (tail) console.error(tail.replace(/^/gm, '  | '));
		}
	} catch (error) {
		failed = true;
		console.error(`FAIL ${viewport.name}: ${error.message}`);
		console.error(`  kept ${outDir}`);
	} finally {
		device.close();
		if (!failed) fs.rmSync(outDir, { recursive: true, force: true });
	}
	return !failed;
}

let ok = true;
for (const viewport of VIEWPORTS) {
	if (!(await runViewport(viewport))) ok = false;
}
process.exit(ok ? 0 : 1);
