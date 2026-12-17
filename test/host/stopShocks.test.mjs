import { strict as assert } from 'node:assert';
import { test } from 'node:test';
import { stopShocks } from '../../interface/src/lib/stopShocks.ts';

test('rejects an HTTP error instead of reporting a stop', async () => {
	const request = async () => new Response(null, { status: 401 });
	await assert.rejects(stopShocks({}, request), /401/);
});

test('sends a stop request and accepts success', async () => {
	const request = async (url, options) => {
		assert.equal(url, '/rest/shock/stop');
		assert.equal(options?.method, 'POST');
		return new Response(null, { status: 200 });
	};
	await stopShocks({}, request);
});
