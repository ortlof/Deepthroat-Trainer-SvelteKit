import { writable } from 'svelte/store';
import { goto } from '$app/navigation';
import { jwtDecode } from 'jwt-decode';

export type userProfile = {
	username: string;
	admin: boolean;
	bearer_token: string;
};

type decodedJWT = {
	username: string;
	admin: boolean;
};

let empty = {
	username: '',
	admin: false,
	bearer_token: ''
};

function createStore() {
	const { subscribe, set } = writable(empty);

	// restore a saved login from localStorage if it is valid JSON
	try {
		const userdata = localStorage.getItem('user');
		if (userdata) {
			set(JSON.parse(userdata));
		}
	} catch {
		try {
			localStorage.removeItem('user');
		} catch {
			/* storage unavailable */
		}
	}

	return {
		subscribe,
		init: (access_token: string) => {
			const decoded: decodedJWT = jwtDecode(access_token);
			const userdata = {
				bearer_token: access_token,
				username: decoded.username,
				admin: decoded.admin
			};
			set(userdata);
			// persist store in sessionStorage / localStorage
			localStorage.setItem('user', JSON.stringify(userdata));
		},
		invalidate: () => {
			set(empty);
			// remove localStorage "user"
			localStorage.removeItem('user');
			// redirect to login page
			goto('/');
		}
	};
}

export const user = createStore();
