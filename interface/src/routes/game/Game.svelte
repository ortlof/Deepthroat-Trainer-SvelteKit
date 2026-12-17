<script lang="ts">
	import { onMount } from 'svelte';
	import { notifications } from '$lib/components/toasts/notifications';
	import {
		trainer,
		authHeaders as authHeader,
		type TrainerCommand,
		type TrainerSettings
	} from '$lib/trainer/client.svelte';
	import { ShockMonitor } from '$lib/shock.svelte';
	import SettingsCard from '$lib/components/SettingsCard.svelte';
	import Ladder from '~icons/tabler/list-numbers';
	import Sliders from '~icons/tabler/adjustments-horizontal';
	import Sparkles from '~icons/tabler/sparkles';
	import Bolt from '~icons/tabler/bolt';

	const settings = trainer.settings;
	const trainerState = trainer.state;

	function command(patch: Partial<TrainerCommand>) {
		return trainer.command(patch);
	}

	function saveSettings(patch: Partial<TrainerSettings>) {
		return trainer.saveSettings(patch);
	}

	const shockMonitor = new ShockMonitor();
	const shock = shockMonitor.state;

	const MAX_LEVELS = 10;
	const PRAISE_PICKS = ['GOOD GIRL', 'GOOD BOY', 'GOOD THING'];
	const COLOURS = [
		'#22d3ee',
		'#a78bfa',
		'#f472b6',
		'#facc15',
		'#4ade80',
		'#fb923c',
		'#60a5fa',
		'#f87171',
		'#34d399',
		'#c084fc'
	];

	/* The level list is edited here: how many levels the game has, and where each one sits on
	 * the measuring range. Everything the trainer does with the goals comes from this list. */
	function levelsInUse(): number[] {
		const count = Math.max(1, Math.min(MAX_LEVELS, Number(settings.level_count) || 1));
		return Array.from({ length: count }, (_, i) => i + 1);
	}

	function levelValue(level: number, which: 'mm' | 'max_mm'): number {
		return Number(settings[`level${level}_${which}`] ?? 0);
	}

	/* The band rail: 0 to 240 mm across, so both thumbs share one scale. */
	/* ------------------------------------------------------------ ladder builder ---
	 * Bands of one width, laid end to end from a starting depth, up to the travel the
	 * calibration measured. The whole ladder comes out of one button instead of ten slider
	 * pairs, and a shape worth keeping can be saved on the device. */
	function travelMm(): number {
		return Number(settings.max_depth_mm ?? 150);
	}
	function ladderWidth(): number {
		return Number(settings.ladder_width ?? 20);
	}
	function ladderBase(): number {
		return Number(settings.ladder_base ?? 0);
	}
	function ladderLevels(base = ladderBase(), width = ladderWidth()): number {
		return Math.min(10, Math.max(1, Math.floor((travelMm() - base + 0.001) / Math.max(1, width))));
	}
	/* How many bands the travel can hold at this width. The Bands slider cannot ask for more
	 * than this, because a band above the travel is a depth the head cannot reach. */
	function ladderFit(base = ladderBase(), width = ladderWidth()): number {
		return ladderLevels(base, width);
	}
	/* What the Bands slider currently means: the operator's number, or as many as fit. */
	function ladderBands(): number {
		const fit = ladderFit();
		return ladderWanted > 0 ? Math.min(ladderWanted, fit) : fit;
	}
	function ladderPreview(): string {
		const base = ladderBase();
		const width = ladderWidth();
		const count = ladderBands();
		const fit = ladderFit();
		const covered = Math.min(travelMm(), base + count * width);
		const capped = count < ladderWanted ? ` — ${fit} is the most that fit` : '';
		return `${count} bands of ${width} mm, ${base}-${covered} mm of ${travelMm()} mm travel${capped}`;
	}
	/* Exactly the same layout the firmware's ladderBuild() makes, so the panel and the page
	 * agree on what the button did. want is the Bands slider; 0 means as many as fit. */
	function buildLadder(base = ladderBase(), width = ladderWidth(), want = ladderWanted) {
		const fit = ladderFit(base, width);
		const count = want > 0 ? Math.min(want, fit) : fit;
		ladderWanted = count;
		const patch: Record<string, number> = { level_count: count };
		for (let i = 0; i < 10; i++) {
			const on = i < count;
			patch[`level${i + 1}_mm`] = on ? base + i * width : 0;
			patch[`level${i + 1}_max_mm`] = on ? Math.min(travelMm(), base + (i + 1) * width) : 0;
		}
		saveSettings(patch as Partial<TrainerSettings>);
	}
	function presetCount(): number {
		return Number(settings.ladder_preset_count ?? 0);
	}
	function presetName(i: number): string {
		return String(settings[`ladder_preset${i + 1}_name`] ?? '');
	}
	function presetSummary(i: number): string {
		if (i >= presetCount()) return 'empty';
		return `${String(settings[`ladder_preset${i + 1}_levels`] ?? 0)} x ${String(settings[`ladder_preset${i + 1}_width`] ?? 0)} mm from ${String(settings[`ladder_preset${i + 1}_base`] ?? 0)}`;
	}
	function savePreset() {
		/* Into the next free slot, or over the last one once all four are used. */
		const slot = Math.min(presetCount(), 3);
		const patch: Record<string, string | number> = {
			[`ladder_preset${slot + 1}_name`]: presetNameField.slice(0, 15),
			[`ladder_preset${slot + 1}_base`]: ladderBase(),
			[`ladder_preset${slot + 1}_width`]: ladderWidth(),
			[`ladder_preset${slot + 1}_levels`]: ladderBands()
		};
		if (slot >= presetCount()) patch.ladder_preset_count = slot + 1;
		saveSettings(patch as Partial<TrainerSettings>);
	}
	function loadPreset(i: number) {
		if (i >= presetCount()) return;
		const base = Number(settings[`ladder_preset${i + 1}_base`] ?? 0);
		const width = Number(settings[`ladder_preset${i + 1}_width`] ?? 20);
		const levels = Number(settings[`ladder_preset${i + 1}_levels`] ?? 0);
		saveSettings({ ladder_base: base, ladder_width: width } as Partial<TrainerSettings>);
		buildLadder(base, width, levels);
	}

	/* A name for the shape worth keeping, and how many bands the operator asked for. */
	let presetNameField = $state('');
	let ladderWanted = $state(0); /* 0 = as many as the travel holds */

	function bandPct(value: number): number {
		return Math.max(0, Math.min(100, (Number(value) / 240) * 100));
	}

	const MIN_BAND = 10; /* the firmware refuses anything narrower, so the rail does too */

	/* Move one end of the band. The other end gives way rather than the band turning inside
	 * out or collapsing to nothing. Called on every pointer move so the rail follows the
	 * finger, and again when the thumb is let go, which is the call that writes to the
	 * device. */
	function setBand(
		level: number,
		which: 'low' | 'high',
		value: number,
		element?: HTMLInputElement
	) {
		let low = levelValue(level, 'mm');
		let high = levelValue(level, 'max_mm');
		if (which === 'low') {
			low = Math.max(0, Math.min(value, high - MIN_BAND));
		} else {
			high = Math.min(240, Math.max(value, low + MIN_BAND));
		}
		settings[`level${level}_mm`] = low;
		settings[`level${level}_max_mm`] = high;
		/* When the band refuses to follow the finger - both ends are already as close as they
		 * may come, or the device sends a narrower band back - the state is often unchanged, so
		 * nothing re-renders and the thumb would stay where it was let go. Put it back by hand. */
		const wanted = which === 'low' ? low : high;
		if (element && Number(element.value) !== wanted) {
			element.value = String(wanted);
		}
	}

	function saveBand(
		level: number,
		which: 'low' | 'high',
		value: number,
		element?: HTMLInputElement
	) {
		setBand(level, which, value, element);
		saveSettings({
			[`level${level}_mm`]: levelValue(level, 'mm'),
			[`level${level}_max_mm`]: levelValue(level, 'max_mm')
		} as Partial<TrainerSettings>);
	}

	function setLevelCount(count: number) {
		saveSettings({ level_count: Math.max(1, Math.min(MAX_LEVELS, count)) });
	}

	/* The ladder is drawn in the units the panel uses, so what is set here is what the ring
	 * shows. Depth 0 is the reference distance, full scale is max_depth_mm. */
	let span = $derived(Math.max(1, Number(settings.max_depth_mm) || 1));

	function barX(value: number): number {
		const mm = Math.max(0, Math.min(span, value));
		return 40 + (mm / span) * 540;
	}

	function barWidth(low: number, high: number): number {
		return Math.max(2, barX(high) - barX(low));
	}

	/* ------------------------------------------------------------ shock output ---
	 * The 433 MHz transmitter on the header. Off unless it is switched on here: the
	 * firmware refuses every command while shock_enabled is false, and every command
	 * ends with a zero-intensity terminator, so one lost packet cannot hold a shock on.
	 */
	const SHOCK_MODELS = ['CaiXianlin', 'Petrainer', 'Petrainer 998DR', 'Wellturn T330', 'D80'];
	/* A test shot needs two clicks within this window. One click only arms the button,
	 * because a shock is a thing that happens to a person. */
	const ARM_MS = 6000;
	let testArmedUntil = $state(0);
	let now = $state(Date.now());
	const testArmed = $derived(now < testArmedUntil);

	function loadShock() {
		return shockMonitor.load();
	}

	/* One shocker setting, written to the device and read back from /rest/shock. */
	function setShock(patch: Record<string, number | boolean>) {
		Object.assign(settings, patch);
		saveSettings(patch as Partial<TrainerSettings>).then(loadShock);
	}

	async function disableAllShocks() {
		settings.shock_enabled = false;
		saveSettings({ shock_enabled: false });
		await shockMonitor.stop();
	}

	/* A test shot at the cap or 30 %, whichever is lower, for 300 ms. */
	async function testFire() {
		const clickedAt = Date.now();
		if (!(clickedAt < testArmedUntil)) {
			testArmedUntil = clickedAt + ARM_MS;
			now = clickedAt;
			return;
		}
		testArmedUntil = 0;
		now = clickedAt;
		try {
			const response = await fetch('/rest/shock/fire', {
				method: 'POST',
				headers: authHeader(),
				body: JSON.stringify({
					type: 'shock',
					intensity: Math.min(30, Number(settings.shock_max_intensity)),
					duration_ms: 300
				})
			});
			const body = await response.json();
			if (response.ok) notifications.success('Test shot sent', 2000);
			else notifications.error(body.error ?? 'Refused (' + response.status + ')', 3000);
		} catch (error) {
			console.error('Error:', error);
		}
		loadShock();
	}

	onMount(() => {
		trainer.loadSettings();
		trainer.loadState();
		loadShock();
		const unsubscribe = trainer.subscribe();
		const timer = setInterval(() => {
			now = Date.now();
		}, 1000);
		const shockTimer = setInterval(loadShock, 2000);
		return () => {
			unsubscribe();
			clearInterval(timer);
			clearInterval(shockTimer);
		};
	});
</script>

<SettingsCard collapsible={false}>
	{#snippet icon()}
		<Bolt class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>The shock output</span>
	{/snippet}

	<!-- The panic control is first on the page, so a hand finds it without scrolling. It is
	     never disabled: pressing it while the output is already off is harmless, and a button
	     that greys itself out in an emergency is a button nobody trusts. -->
	<div class="rounded-box bg-base-100 flex flex-wrap items-center gap-3 p-3">
		<button class="btn btn-error btn-lg" onclick={disableAllShocks}>DISABLE ALL SHOCKS</button>
		<div class="label">
			{#if shock.enabled}
				Armed: {shock.model}, at most {shock.max_intensity} % for {shock.max_duration_ms} ms, one command
				every {shock.min_gap_ms} ms.
			{:else}
				Off. Nothing is transmitted.
			{/if}
			Data on GPIO {shock.pin}. {shock.frames} frames sent, {shock.rejects} refused{shock.last_reason
				? ' (last: ' + shock.last_reason + ')'
				: ''}.
		</div>
	</div>

	<div class="mt-2 grid grid-cols-1 gap-x-8 gap-y-2 md:grid-cols-2">
		<div class="fieldset">
			<label class="label cursor-pointer justify-start" for="shockenabled">
				<input
					id="shockenabled"
					type="checkbox"
					class="toggle toggle-error mr-3"
					checked={settings.shock_enabled}
					onchange={(event) => setShock({ shock_enabled: event.currentTarget.checked })}
				/>
				<span class="text-base">Shocks are allowed</span>
			</label>
			<div class="label">
				While this is off the firmware refuses every command with 409. On, a game mode or the test
				button can transmit, within the caps below. The switch is stored, so it survives a restart:
				press DISABLE ALL SHOCKS when the session ends.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="shockmodel">Shocker model</label>
			<select
				id="shockmodel"
				class="select select-bordered"
				value={settings.shock_model}
				onchange={(event) => setShock({ shock_model: Number(event.currentTarget.value) })}
			>
				{#each SHOCK_MODELS as name, index (name)}
					<option value={index}>{name}</option>
				{/each}
			</select>
			<div class="label">
				The receiver family cannot be heard over the air, so this must match the shocker in the
				room.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="shockid">Receiver id ({settings.shock_id})</label>
			<input
				id="shockid"
				type="number"
				min="0"
				max="65535"
				step="1"
				class="input input-bordered"
				bind:value={settings.shock_id}
				onchange={() => setShock({ shock_id: Number(settings.shock_id) })}
			/>
			<div class="label">The pair code of the receiver. Most shockers ship at 1.</div>
		</div>

		<div class="fieldset">
			<label class="label" for="shockchannel">Channel ({settings.shock_channel})</label>
			<select
				id="shockchannel"
				class="select select-bordered"
				value={settings.shock_channel}
				onchange={(event) => setShock({ shock_channel: Number(event.currentTarget.value) })}
			>
				{#each [0, 1, 2, 3] as channel (channel)}
					<option value={channel}>{channel}</option>
				{/each}
			</select>
			<div class="label">Which output of a multi-channel receiver the command goes to.</div>
		</div>

		<div class="fieldset">
			<label class="label" for="shockintensity"
				>Highest intensity ({settings.shock_max_intensity} %)</label
			>
			<input
				id="shockintensity"
				type="range"
				class="range range-error"
				min="0"
				max="100"
				step="1"
				bind:value={settings.shock_max_intensity}
				onchange={() => setShock({ shock_max_intensity: Number(settings.shock_max_intensity) })}
			/>
			<div class="label">
				The firmware clamps every request to this, so a game mode cannot go past the number set
				here.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="shockduration"
				>Longest command ({settings.shock_max_duration_ms} ms)</label
			>
			<input
				id="shockduration"
				type="range"
				class="range range-error"
				min="50"
				max="5000"
				step="50"
				bind:value={settings.shock_max_duration_ms}
				onchange={() => setShock({ shock_max_duration_ms: Number(settings.shock_max_duration_ms) })}
			/>
			<div class="label">
				Longer requests are shortened to this. Every command ends with a zero-intensity terminator,
				so one lost packet cannot hold a shock on.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="shockgap"
				>Shortest pause between commands ({settings.shock_min_gap_ms} ms)</label
			>
			<input
				id="shockgap"
				type="range"
				class="range range-error"
				min="100"
				max="5000"
				step="50"
				bind:value={settings.shock_min_gap_ms}
				onchange={() => setShock({ shock_min_gap_ms: Number(settings.shock_min_gap_ms) })}
			/>
			<div class="label">
				A command that arrives sooner is refused with 429. This keeps a fast game from streaming
				commands at the receiver.
			</div>
		</div>
	</div>

	<div class="mt-2 flex flex-wrap items-center gap-2">
		<button
			class="btn btn-sm {testArmed ? 'btn-error' : 'btn-outline'}"
			onclick={testFire}
			disabled={!shock.enabled || !shock.ready}
		>
			{testArmed ? 'CLICK AGAIN TO SEND' : 'Test shot'}
		</button>
		<span class="label">
			One shock of at most 30 % for 300 ms. Two clicks within six seconds. Nothing happens while the
			output is off.
		</span>
	</div>
</SettingsCard>

<SettingsCard collapsible={false}>
	{#snippet icon()}
		<Ladder class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>The level ladder</span>
	{/snippet}

	<div class="fieldset">
		<label class="label" for="count">Levels in the game ({levelsInUse().length})</label>
		<input
			id="count"
			type="range"
			class="range range-primary"
			min="1"
			max={MAX_LEVELS}
			step="1"
			value={settings.level_count}
			onchange={(event) => setLevelCount(Number(event.currentTarget.value))}
		/>
		<div class="label">
			One to ten levels. Levels beyond this are kept but not used, so shrinking the game and growing
			it again does not lose the numbers.
		</div>
	</div>

	<!-- The ladder: every level's band on the measuring range, which is the same range the
	     ring shows. A glance here says whether the game is set up sanely. -->
	<div class="rounded-box bg-base-100 mt-2 p-3">
		<svg viewBox="0 0 620 {26 + levelsInUse().length * 24}" class="w-full">
			<line x1="40" y1="14" x2="580" y2="14" stroke="currentColor" stroke-opacity="0.3" />
			{#each [0, 0.25, 0.5, 0.75, 1] as f}
				<line
					x1={40 + f * 540}
					y1="10"
					x2={40 + f * 540}
					y2="18"
					stroke="currentColor"
					stroke-opacity="0.3"
				/>
				<text
					x={40 + f * 540}
					y="8"
					text-anchor="middle"
					class="fill-current"
					style="font-size:9px;opacity:0.7">{(span * f).toFixed(0)}</text
				>
			{/each}
			{#each levelsInUse() as level (level)}
				<text x="4" y={34 + (level - 1) * 24} class="fill-current" style="font-size:11px">
					L{level}
				</text>
				<rect
					x={barX(levelValue(level, 'mm'))}
					y={22 + (level - 1) * 24}
					width={barWidth(levelValue(level, 'mm'), levelValue(level, 'max_mm'))}
					height="14"
					rx="4"
					fill={COLOURS[(level - 1) % COLOURS.length]}
					opacity={trainerState.goal_level === level ? 1 : 0.5}
				/>
				<text
					x={barX(levelValue(level, 'max_mm')) + 6}
					y={33 + (level - 1) * 24}
					class="fill-current"
					style="font-size:10px;opacity:0.8"
				>
					{levelValue(level, 'mm').toFixed(0)}-{levelValue(level, 'max_mm').toFixed(0)}
				</text>
			{/each}
		</svg>
		<div class="label">
			Millimetres of depth, the same scale as the ring. The bright bar is the level the trainer is
			holding now ({trainerState.goal_level === 0
				? 'none: free play'
				: 'level ' + trainerState.goal_level}).
		</div>
	</div>

	<div class="mt-4 flex flex-wrap gap-2">
		{#each levelsInUse() as level (level)}
			<button
				class="btn btn-sm"
				class:btn-primary={trainerState.goal_level === level}
				onclick={() => command({ goal_level: level })}>Hold level {level}</button
			>
		{/each}
		<button
			class="btn btn-sm"
			class:btn-primary={trainerState.goal_level === 0}
			onclick={() => command({ goal_level: 0 })}>Free play</button
		>
	</div>
	<div class="label">
		Depth {trainerState.depth_mm.toFixed(0)} mm, at {trainerState.level_name}. In band: {trainerState.in_zone
			? 'yes'
			: 'no'}.
	</div>
</SettingsCard>

<SettingsCard collapsible={false} open={false}>
	{#snippet icon()}
		<Ladder class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>Ladder builder</span>
	{/snippet}

	<div class="label">
		Bands of one width, laid end to end from a starting depth, across the travel the calibration
		measured. This is the same layout the panel's guide leaves behind.
	</div>

	<div class="grid grid-cols-1 gap-x-8 gap-y-2 md:grid-cols-2">
		<div class="fieldset">
			<label class="label" for="ladderWidth">Band width ({ladderWidth()} mm)</label>
			<input
				id="ladderWidth"
				type="range"
				class="range range-primary"
				min="5"
				max="60"
				step="1"
				value={ladderWidth()}
				onchange={(event) =>
					saveSettings({
						ladder_width: Number(event.currentTarget.value)
					} as Partial<TrainerSettings>)}
			/>
		</div>
		<div class="fieldset">
			<label class="label" for="ladderBands">
				Bands ({ladderBands()} of {ladderFit()} that fit)
			</label>
			<input
				id="ladderBands"
				type="range"
				class="range range-primary"
				min="1"
				max="10"
				step="1"
				value={ladderBands()}
				onchange={(event) =>
					buildLadder(ladderBase(), ladderWidth(), Number(event.currentTarget.value))}
			/>
		</div>
		<div class="fieldset">
			<label class="label" for="ladderBase">First band starts at ({ladderBase()} mm)</label>
			<input
				id="ladderBase"
				type="range"
				class="range range-primary"
				min="0"
				max="60"
				step="5"
				value={ladderBase()}
				onchange={(event) =>
					saveSettings({
						ladder_base: Number(event.currentTarget.value)
					} as Partial<TrainerSettings>)}
			/>
		</div>
	</div>

	<div class="label font-medium">{ladderPreview()}</div>

	<div class="mt-2 flex flex-wrap items-center gap-2">
		<button class="btn btn-primary btn-sm" onclick={() => buildLadder()}>BUILD LADDER</button>
		<input
			class="input input-bordered input-sm w-40"
			type="text"
			placeholder="preset name"
			bind:value={presetNameField}
		/>
		<button class="btn btn-sm" onclick={savePreset}>SAVE PRESET</button>
	</div>

	<div class="mt-3 flex flex-wrap gap-2">
		{#each [0, 1, 2, 3] as slot (slot)}
			<button
				class="btn btn-sm {slot < presetCount() ? 'btn-secondary' : 'btn-ghost'}"
				disabled={slot >= presetCount()}
				onclick={() => loadPreset(slot)}
			>
				{presetName(slot) || `slot ${slot + 1}`} — {presetSummary(slot)}
			</button>
		{/each}
	</div>
</SettingsCard>

<SettingsCard collapsible={false} open={false}>
	{#snippet icon()}
		<Ladder class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>Bands</span>
	{/snippet}

	<div class="grid grid-cols-1 gap-x-8 gap-y-2 md:grid-cols-2">
		{#each levelsInUse() as level (level)}
			{@const low = levelValue(level, 'mm')}
			{@const high = levelValue(level, 'max_mm')}
			<div class="fieldset">
				<label class="label" for="band{level}">
					<span class="badge badge-sm" style="background:{COLOURS[(level - 1) % COLOURS.length]}"
					></span>
					Level {level}: {low.toFixed(0)} to {high.toFixed(0)} mm
					<span class="opacity-60">({(high - low).toFixed(0)} mm wide)</span>
				</label>
				<!-- One rail, two thumbs: the level's band, dragged by either end. -->
				<div class="range-dual">
					<div class="range-dual-track">
						<div
							class="range-dual-fill"
							style="left:{bandPct(low)}%; right:{100 - bandPct(high)}%"
						></div>
					</div>
					<input
						id="band{level}"
						class="range-dual-input"
						type="range"
						min="0"
						max="240"
						step="5"
						aria-label="Level {level} starts at"
						value={low}
						oninput={(event) =>
							setBand(level, 'low', Number(event.currentTarget.value), event.currentTarget)}
						onchange={(event) =>
							saveBand(level, 'low', Number(event.currentTarget.value), event.currentTarget)}
					/>
					<input
						class="range-dual-input"
						type="range"
						min="0"
						max="240"
						step="5"
						aria-label="Level {level} counts up to"
						value={high}
						oninput={(event) =>
							setBand(level, 'high', Number(event.currentTarget.value), event.currentTarget)}
						onchange={(event) =>
							saveBand(level, 'high', Number(event.currentTarget.value), event.currentTarget)}
					/>
				</div>
				<div class="label">
					A goal counts only between these two depths. Past the upper limit it is not the goal. The
					two ends cannot come closer than ten millimetres, because a narrower band is a target
					nobody can hit.
				</div>
			</div>
		{/each}
	</div>
</SettingsCard>

<SettingsCard collapsible={false} open={false}>
	{#snippet icon()}
		<Sliders class="mr-2 h-6 w-6 shrink-0 self-end" />
	{/snippet}
	{#snippet title()}
		<span>How the game is played</span>
	{/snippet}

	<div class="grid grid-cols-1 gap-x-8 gap-y-2 md:grid-cols-2">
		<div class="fieldset">
			<label class="label" for="playmode">Play mode</label>
			<select
				id="playmode"
				class="select select-bordered"
				bind:value={settings.play_mode}
				onchange={() => saveSettings({ play_mode: Number(settings.play_mode) })}
			>
				<option value={0}>Hold the goal</option>
				<option value={1}>Count reps</option>
			</select>
			<div class="label">
				Reps: hold the goal for the hold time, then come fully back to 0. Each return counts one
				rep.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="order">Level order</label>
			<select
				id="order"
				class="select select-bordered"
				value={settings.level_count_down ? 1 : 0}
				onchange={(event) =>
					saveSettings({ level_count_down: Number(event.currentTarget.value) === 1 })}
			>
				<option value={0}>Climb: level 1 up to level {levelsInUse().length}</option>
				<option value={1}>Count down: level {levelsInUse().length} back to level 1</option>
			</select>
			<div class="label">
				Which way a run walks through the levels. Counting down starts at the deepest level and
				works back to the easiest, and in rep mode with free play the run starts there too.
			</div>
		</div>

		<div class="fieldset">
			<label class="label cursor-pointer justify-start" for="advance">
				<input
					id="advance"
					type="checkbox"
					class="toggle toggle-primary mr-3"
					bind:checked={settings.auto_advance}
					onchange={() => saveSettings({ auto_advance: settings.auto_advance })}
				/>
				<span class="text-base">Move to the next level by itself</span>
			</label>
			<div class="label">
				Holding: after every completed hold. Reps: after every finished set, so a run is one set per
				level. The last level of the walk ends the run with the praise.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="hold">Hold time ({settings.hold_seconds.toFixed(1)} s)</label>
			<input
				id="hold"
				type="range"
				class="range range-primary"
				min="0.5"
				max="30"
				step="0.5"
				bind:value={settings.hold_seconds}
				onchange={() => saveSettings({ hold_seconds: Number(settings.hold_seconds) })}
			/>
			<div class="label">
				How long the goal must be held before it counts. In rep mode the same time applies to every
				rep.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="repstarget">
				Reps in a set ({settings.reps_target === 0
					? 'count up'
					: settings.reps_target + ' to finish'})
			</label>
			<input
				id="repstarget"
				type="range"
				class="range range-primary"
				min="0"
				max="50"
				step="1"
				bind:value={settings.reps_target}
				onchange={() => saveSettings({ reps_target: Number(settings.reps_target) })}
			/>
			<div class="label">
				0 counts up without a target. A number counts down from it, and a set ends when it is done.
				{trainerState.session_active
					? ' Running: ' + trainerState.rep_count + ' done, ' + trainerState.reps_left + ' to go.'
					: ''}
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="breakseconds">
				Rest between reps ({settings.break_seconds === 0
					? 'off'
					: settings.break_seconds + ' s, counting down'})
			</label>
			<input
				id="breakseconds"
				type="range"
				class="range range-primary"
				min="0"
				max="120"
				step="5"
				bind:value={settings.break_seconds}
				onchange={() => saveSettings({ break_seconds: Number(settings.break_seconds) })}
			/>
			<div class="label">
				The rest counts down on the panel where the depth number sits, and the depth drops to the
				line below it for the duration. The countdown running out only stops the clock; the reps
				decide when the set is over. 0 turns the break off.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="breakdepth">
				Out enough to rest ({settings.break_depth_mm} mm)
			</label>
			<input
				id="breakdepth"
				type="range"
				class="range range-primary"
				min="0"
				max="60"
				step="1"
				bind:value={settings.break_depth_mm}
				onchange={() => saveSettings({ break_depth_mm: Number(settings.break_depth_mm) })}
			/>
			<div class="label">
				A rest begins when the depth comes back to this or shallower, so a break does not have to be
				a full return - useful when the cage does not have the room for one. The next rep can start
				from anywhere past it.
			</div>
		</div>

		<div class="fieldset">
			<label class="label" for="stop"
				>End a run after ({Number(settings.session_stop_s).toFixed(0)} s without a reading)</label
			>
			<input
				id="stop"
				type="range"
				class="range range-secondary"
				min="2"
				max="60"
				step="1"
				bind:value={settings.session_stop_s}
				onchange={() => saveSettings({ session_stop_s: Number(settings.session_stop_s) })}
			/>
			<div class="label">No usable distance for this long ends the run and stores its totals.</div>
		</div>

		<div class="fieldset">
			<label class="label" for="praise">Words when a run is finished</label>
			<input
				id="praise"
				type="text"
				maxlength="20"
				class="input input-bordered w-full uppercase"
				bind:value={settings.praise}
				onchange={() => saveSettings({ praise: String(settings.praise) })}
			/>
			<div class="flex flex-wrap gap-2 pt-2">
				{#each PRAISE_PICKS as pick}
					<button
						class="btn btn-sm"
						class:btn-primary={settings.praise === pick}
						onclick={() => {
							settings.praise = pick;
							saveSettings({ praise: pick });
						}}>{pick}</button
					>
				{/each}
			</div>
			<div class="label">
				Shown by the animation that ends a run. About twelve characters fit the panel.
			</div>
		</div>
	</div>

	<div class="mt-2 flex flex-wrap gap-2">
		<button
			class="btn btn-sm btn-primary inline-flex items-center"
			onclick={() => command({ session_start: true })}
		>
			<Sparkles class="mr-2 h-4 w-4" /><span>Start a run</span>
		</button>
		<button
			class="btn btn-sm inline-flex items-center"
			onclick={() => command({ session_stop: true })}
		>
			<span>Stop it</span>
		</button>
		<button
			class="btn btn-sm"
			onclick={() => command({ fx: 2, fx_count: 10, fx_text: settings.praise })}
		>
			Preview the praise
		</button>
	</div>
	<div class="label">{trainerState.notice ? trainerState.notice : 'The trainer reports here.'}</div>
</SettingsCard>
