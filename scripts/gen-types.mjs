#!/usr/bin/env node
/* Generate the TypeScript contract from schema/trainer.json.
 *
 * The schema is the single source: the firmware has a host test that its JSON
 * keys match it, and this script makes the browser types and defaults match it
 * too. No dependency.
 *
 *   node scripts/gen-types.mjs
 */

import { readFileSync, writeFileSync, mkdirSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const schema = JSON.parse(readFileSync(join(root, 'schema/trainer.json'), 'utf8'));
const output = join(root, 'interface/src/lib/trainer/types.generated.ts');

const tsType = (type) => {
	if (type === 'number' || type === 'boolean' || type === 'string') return type;
	throw new Error(`unknown schema type: ${type}`);
};

function interfaceBlock(name, fields, extra = '') {
	const lines = Object.entries(fields).map(
		([key, def]) => `\t${key}: ${tsType(def.type)};`
	);
	return `export interface ${name} {\n${lines.join('\n')}\n${extra}}\n`;
}

function defaultsBlock(typeName, name, fields) {
	const lines = Object.entries(fields).map(([key, def]) => {
		if (def.default === undefined) throw new Error(`missing default for ${key}`);
		const value = typeof def.default === 'string' ? `'${def.default.replaceAll("'", "\\'")}'` : String(def.default);
		return `\t${key}: ${value}`;
	});
	return `export const ${name}: ${typeName} = {\n${lines.join(',\n')}\n};\n`;
}

const out = `/* Generated from schema/trainer.json by scripts/gen-types.mjs. Do not edit. */

${interfaceBlock('TrainerState', schema.state)}
${interfaceBlock('TrainerCommand', schema.commands)}
${interfaceBlock('TrainerSettings', schema.settings, '\t/* Dynamic level and preset keys are read by name. */\n\t[key: string]: number | boolean | string;\n')}
${defaultsBlock('TrainerState', 'trainerStateDefaults', schema.state)}
${defaultsBlock('TrainerSettings', 'trainerSettingsDefaults', schema.settings)}`;

mkdirSync(dirname(output), { recursive: true });
writeFileSync(output, out);
console.log(`wrote ${output}`);
