<script lang="ts">
	import { onMount } from 'svelte';
	import {
		trainer,
		type TrainerCommand,
		type TrainerSettings
	} from '$lib/trainer/client.svelte';
	import SettingsCard from '$lib/components/SettingsCard.svelte';
	import Ruler from '~icons/tabler/ruler-measure';
	import Sparkles from '~icons/tabler/sparkles';
	import Palette from '~icons/tabler/palette';
	import { ShockMonitor } from '$lib/shock.svelte';
	import Bolt from '~icons/tabler/bolt';

	/* The panel's palette. The fallbacks are the same values the firmware ships with, so the page
	 * shows the colours actually in use even before anything has been chosen. */
	const colourFields = [
		{ key: 'colour_bg', label: 'Background', fallback: '#000000' },
		{ key: 'colour_track', label: 'Ring track', fallback: '#383838' },
		{ key: 'colour_accent', label: 'Ring value', fallback: '#00ffff' },
		{ key: 'colour_zone', label: 'In the band', fallback: '#00ff00' },
		{ key: 'colour_done', label: 'Hold complete', fallback: '#ffffff' },
		{ key: 'colour_goal', label: 'Goal tick', fallback: '#ffa500' },
		{ key: 'colour_peak', label: 'Peak tick', fallback: '#7b7d7b' },
		{ key: 'colour_text', label: 'Text', fallback: '#ffffff' },
		{ key: 'colour_dim', label: 'Dim text', fallback: '#9c9d9c' },
		{ key: 'colour_warn', label: 'Warning', fallback: '#ff0000' }
	] as const;

	function resetColours() {
		const patch: Record<string, string> = {};
		for (const field of colourFields) {
			patch[field.key] = field.fallback;
		}
		saveSettings(patch as Partial<TrainerSettings>);
	}

	const settings = trainer.settings;
	const trainerState = trainer.state;

	function saveSettings(patch: Partial<TrainerSettings>) {
		return trainer.saveSettings(patch);
	}

	function command(patch: Partial<TrainerCommand>) {
		return trainer.command(patch);
	}

	/* The 433 MHz output as the firmware reports it. The full set of controls lives on the
	 * Game page; this page shows the state and carries the same panic button, so the switch
	 * can be turned off from wherever the operator happens to be. */
	const shockMonitor = new ShockMonitor();
	const shock = shockMonitor.state;
	const loadShock = () => shockMonitor.load();
	const disableAllShocks = () => shockMonitor.stop();

	/* Play one of the panel animations now, so it can be seen without doing a rep. */
	function playEffect(kind: number) {
		const patch =
			kind === 2
				? { fx: 2, fx_count: trainerState.rep_count || 5, fx_text: settings.praise }
				: { fx: 1, fx_count: (trainerState.rep_count || 0) + 1 };
		return command(patch);
	}

	onMount(() => {
		trainer.loadSettings();
		trainer.loadState();
		loadShock();
		const unsubscribe = trainer.subscribe();
		const shockTimer = setInterval(loadShock, 3000);
		return () => {
			unsubscribe();
			clearInterval(shockTimer);
		};
	});
</script>

<SettingsCard collapsible={false}>
	{#snippet icon()}
		<Ruler class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>Calibration</span>
	{/snippet}

	<div class="grid grid-cols-1 gap-x-8 gap-y-2 md:grid-cols-2">
		<div class="fieldset">
			<label class="label" for="reference">
				Zero reference ({settings.reference_mm.toFixed(0)} mm)
			</label>
			<input
				id="reference"
				type="range"
				class="range range-primary"
				min="20"
				max="240"
				step="1"
				bind:value={settings.reference_mm}
				onchange={() => saveSettings({ reference_mm: settings.reference_mm })}
			/>
			<div class="label">
				The distance at which the depth counts as 0. Everything closer is depth.
			</div>
			<div class="label">
				Right now: {trainerState.depth_raw_mm >= 0
					? trainerState.depth_raw_mm.toFixed(0) + ' mm'
					: '--'} in front of the sensor, depth {trainerState.depth_mm.toFixed(1)} mm.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="maxdepth">Full scale ({settings.max_depth_mm.toFixed(0)} mm)</label>
			<input
				id="maxdepth"
				type="range"
				class="range range-primary"
				min="10"
				max="240"
				step="5"
				bind:value={settings.max_depth_mm}
				onchange={() => saveSettings({ max_depth_mm: settings.max_depth_mm })}
			/>
			<div class="label">The ring is full at this depth, and the depth is clamped here.</div>
		</div>

		<div class="fieldset">
			<label class="label" for="calibration">
				Calibration ({settings.calibration_mm.toFixed(1)} mm)
			</label>
			<input
				id="calibration"
				type="range"
				class="range range-secondary"
				min="-60"
				max="60"
				step="0.5"
				bind:value={settings.calibration_mm}
				onchange={() => saveSettings({ calibration_mm: settings.calibration_mm })}
			/>
			<div class="label">
				Added to every distance. "Zero here" on the trainer page writes this value so the distance
				in front of the sensor means depth 0.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="tau">Smoothing ({settings.filter_tau_s.toFixed(2)} s)</label>
			<input
				id="tau"
				type="range"
				class="range range-secondary"
				min="0"
				max="1"
				step="0.05"
				bind:value={settings.filter_tau_s}
				onchange={() => saveSettings({ filter_tau_s: settings.filter_tau_s })}
			/>
			<div class="label">Time constant of the filter. 0 shows the raw sensor, which is noisy.</div>
		</div>

		<div class="fieldset">
			<label class="label" for="units">Units</label>
			<select
				id="units"
				class="select select-primary w-full"
				value={settings.units}
				onchange={(event) => saveSettings({ units: Number(event.currentTarget.value) })}
			>
				<option value={0}>millimetres</option>
				<option value={1}>centimetres</option>
				<option value={2}>inches</option>
			</select>
			<div class="label">The panel and the live readout follow this.</div>
		</div>
	</div>
</SettingsCard>

<SettingsCard collapsible={false}>
	{#snippet icon()}
		<Sparkles class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>Panel animations</span>
	{/snippet}

	<div class="text-base">
		One rep plays the count with the reminder to come all the way back out. The last rep of a set
		plays the praise animation. Both play on the panel whether or not this page is open.
	</div>

	<div class="flex flex-wrap gap-2 pt-4">
		<button class="btn btn-primary inline-flex items-center" onclick={() => playEffect(1)}>
			<Sparkles class="mr-2 h-5 w-5" /><span>Play the rep animation</span>
		</button>
		<button class="btn inline-flex items-center" onclick={() => playEffect(2)}>
			<Sparkles class="mr-2 h-5 w-5" /><span>Play the praise animation</span>
		</button>
	</div>
	<div class="label">
		The praise animation says "{settings.praise}" and the count of the last set.
	</div>
</SettingsCard>

<SettingsCard collapsible={false} open={false}>
	{#snippet icon()}
		<Palette class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>Panel colours</span>
	{/snippet}

	<div class="label">
		What the trainer's panel draws with. A change repaints the panel at once, so the picker and the
		panel do not sit out of step.
	</div>

	<div class="grid grid-cols-1 gap-x-8 gap-y-2 md:grid-cols-2">
		{#each colourFields as field (field.key)}
			<label class="label flex cursor-pointer items-center gap-3" for={field.key}>
				<input
					id={field.key}
					type="color"
					class="h-9 w-14 cursor-pointer rounded border border-base-300 bg-transparent p-0"
					value={String(settings[field.key] ?? field.fallback)}
					onchange={(event) =>
						saveSettings({ [field.key]: event.currentTarget.value } as Partial<TrainerSettings>)}
				/>
				<span>{field.label}</span>
			</label>
		{/each}
	</div>

	<div class="mt-3">
		<button class="btn btn-sm" onclick={resetColours}>RESET TO DEFAULTS</button>
	</div>
</SettingsCard>

<SettingsCard collapsible={false} open={false}>
	{#snippet icon()}
		<Bolt class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>The 433 MHz output</span>
	{/snippet}

	<div class="label">
		The game can send one shock command to a collar receiver through the module on GPIO {shock.pin}.
		Switch it on, choose the model and set the caps on the Game page; this page only shows the state
		and carries the panic button.
	</div>

	<div class="rounded-box bg-base-100 p-3">
		{#if shock.enabled}
			<span class="text-error font-bold">ARMED</span>
			- {shock.model}, at most {shock.max_intensity} % for {shock.max_duration_ms} ms, one command every
			{shock.min_gap_ms} ms.
		{:else}
			<span class="font-bold">Off.</span> Nothing is transmitted.
		{/if}
		<span class="text-base-content/60 ml-2"
			>{shock.frames} frames sent, {shock.rejects} refused.</span
		>
	</div>

	<div class="mt-3 flex flex-wrap gap-2">
		<button class="btn btn-error" onclick={disableAllShocks}>DISABLE ALL SHOCKS</button>
		<a class="btn btn-sm" href="/game">Open the controls</a>
	</div>
</SettingsCard>
