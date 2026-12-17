export async function stopShocks(headers: HeadersInit, request: typeof fetch = fetch): Promise<void> {
	const response = await request('/rest/shock/stop', { method: 'POST', headers });
	if (!response.ok) throw new Error(`Stop failed (${response.status})`);
}
