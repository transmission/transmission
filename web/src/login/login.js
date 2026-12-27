import { AuthManager } from '../auth-manager.js';
import { getAppRoot } from '../utils.js';

const errorMessages = {
  blocked: 'Too many failed logins. Transmission is refusing new attempts.',
  incorrect: 'The username or password you entered is incorrect.',
};

const openWebApp = () => {
  globalThis.location.href = `${getAppRoot()}/`;
};

const showError = (message) => {
  const element = document.querySelector('#login-error');
  element.textContent = message;
  element.classList.remove('hidden');
  element.classList.add('draw-attention');
};

document.addEventListener('DOMContentLoaded', async () => {
  const loginForm = document.querySelector('#login-form');

  loginForm.addEventListener('submit', async (event) => {
    event.preventDefault();
    document.querySelector('#login-error').classList.remove('draw-attention');

    const result = await AuthManager.logIn(
      document.querySelector('#username').value,
      document.querySelector('#password').value,
    );
    if (result === 'ok') {
      openWebApp();
    } else {
      showError(errorMessages[result]);
    }
  });

  // Bookmarks and other tabs can lead here when no login is needed.
  if (await AuthManager.isLoggedIn()) {
    openWebApp();
  }
});
