import type { Component } from 'svelte';
import { modals, type ModalComponent } from 'svelte-modals';

/* svelte-modals types ask for a component that includes its injected isOpen/close/id
 * props. Svelte 5 components declare only their own props, so keep the one cast at
 * this seam instead of repeating it at every modal.open call site. */
export function openModal<P extends Record<string, any>>(
	component: Component<P, any, any>,
	props?: Omit<P, 'isOpen'>
) {
	return modals.open(component as ModalComponent<any, any, any>, props);
}
