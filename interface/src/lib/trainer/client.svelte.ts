/*
 * The one browser client for the trainer contract.
 *
 * Types and defaults come from schema/trainer.json (generated into
 * types.generated.ts). The firmware has a host test that its JSON keys match
 * that schema, so a field cannot drift on one side without failing a test.
 *
 * Pages read `trainer.state` and `trainer.settings` directly. Transport is
 * hidden: WebSocket when a page wants live state, one serialised settings writer
 * when it saves, and the same auth header for every call.
 */

import { get } from 'svelte/store';
import { page } from '$app/state';
import { user } from '$lib/stores/user';
import { socket } from '$lib/stores/socket';
import { notifications } from '$lib/components/toasts/notifications';
import {
	trainerStateDefaults,
	trainerSettingsDefaults,
	type TrainerState,
	type TrainerCommand,
	type TrainerSettings
} from './types.generated';

export type { TrainerState, TrainerCommand, TrainerSettings };

/* The header every trainer/shock endpoint wants. Exported so the shock page can
 * use the same rule instead of copying it. */
export function authHeaders(): HeadersInit {
	return {
		Authorization: page.data.features.security ? 'Bearer ' + get(user).bearer_token : 'Basic',
		'Content-Type': 'application/json'
	};
}

class TrainerClient {
	state = $state<TrainerState>({ ...trainerStateDefaults });
	settings = $state<TrainerSettings>({ ...trainerSettingsDefaults });

	private pending: Partial<TrainerSettings> = {};
	private drain: Promise<void> | null = null;

	async loadState(): Promise<void> {
		try {
			const response = await fetch('/rest/trainerState', { headers: authHeaders() });
			if (response.ok) Object.assign(this.state, await response.json());
		} catch (error) {
			console.error('trainer state:', error);
		}
	}

	async loadSettings(): Promise<void> {
		try {
			const response = await fetch('/rest/trainerSettings', { headers: authHeaders() });
			if (response.ok) Object.assign(this.settings, await response.json());
		} catch (error) {
			console.error('trainer settings:', error);
		}
	}

	/* A command is a POST to the same object; the reply is the new state. */
	async command(patch: Partial<TrainerCommand>): Promise<void> {
		try {
			const response = await fetch('/rest/trainerState', {
				method: 'POST',
				headers: authHeaders(),
				body: JSON.stringify(patch)
			});
			if (response.ok) {
				Object.assign(this.state, await response.json());
			} else {
				notifications.error('Command rejected (' + response.status + ')', 3000);
			}
		} catch (error) {
			console.error('trainer command:', error);
		}
	}

	/* One writer at a time. Every reply carries the whole settings object, so a
	 * slow answer must not put the older value of another field back. */
	saveSettings(patch: Partial<TrainerSettings>): Promise<void> {
		Object.assign(this.pending, patch);
		if (!this.drain) this.drain = this.flushSettings().finally(() => (this.drain = null));
		return this.drain;
	}

	private async flushSettings(): Promise<void> {
		while (Object.keys(this.pending).length > 0) {
			const patch = this.pending;
			this.pending = {};
			try {
				const response = await fetch('/rest/trainerSettings', {
					method: 'POST',
					headers: authHeaders(),
					body: JSON.stringify(patch)
				});
				if (response.ok) {
					Object.assign(this.settings, await response.json());
				} else {
					notifications.error('Setting rejected (' + response.status + ')', 3000);
				}
			} catch (error) {
				console.error('trainer settings save:', error);
			}
		}
	}

	/* Live state over the existing `trainer` WebSocket event. */
	subscribe(): () => void {
		return socket.on<TrainerState>('trainer', (data) => Object.assign(this.state, data));
	}
}

export const trainer = new TrainerClient();
