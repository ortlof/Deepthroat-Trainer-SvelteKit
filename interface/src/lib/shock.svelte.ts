import { notifications } from '$lib/components/toasts/notifications';
import { authHeaders } from '$lib/trainer/client.svelte';
import { stopShocks } from '$lib/stopShocks';

export interface ShockStatus {
	enabled: boolean;
	model: string;
	id: number;
	channel: number;
	max_intensity: number;
	max_duration_ms: number;
	min_gap_ms: number;
	pin: number;
	ready: boolean;
	active: boolean;
	frames: number;
	rejects: number;
	last_reason: string;
}

export class ShockMonitor {
	state = $state<ShockStatus>({
		enabled: false,
		model: 'petrainer',
		id: 1,
		channel: 0,
		max_intensity: 30,
		max_duration_ms: 2000,
		min_gap_ms: 500,
		pin: 2,
		ready: false,
		active: false,
		frames: 0,
		rejects: 0,
		last_reason: ''
	});

	async load(): Promise<void> {
		try {
			const response = await fetch('/rest/shock', { method: 'GET', headers: authHeaders() });
			if (response.ok) Object.assign(this.state, await response.json());
		} catch (error) {
			console.error('Error:', error);
		}
	}

	async stop(): Promise<void> {
		try {
			await stopShocks(authHeaders());
			notifications.success('Stop requested; output disabled', 3000);
		} catch (error) {
			console.error('Error:', error);
			notifications.error('The stop did not get through', 3000);
		}
		await this.load();
	}
}
