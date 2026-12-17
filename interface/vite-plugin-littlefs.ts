import type { Plugin } from 'vite';

export default function viteLittleFS(): Plugin[] {
	return [{
		name: 'vite-plugin-littlefs',
		enforce: 'post',
		apply: 'build',
		config(config) {
			const output = config.build?.rollupOptions?.output;
			for (const options of Array.isArray(output) ? output : output ? [output] : []) {
				for (const key of ['assetFileNames', 'chunkFileNames', 'entryFileNames'] as const) {
					const value = options[key];
					if (typeof value === 'string') options[key] = value.replace('.[hash]', '');
				}
			}
		}
	}];
}
