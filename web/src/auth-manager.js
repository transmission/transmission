import { getAppRoot } from './utils.js';

// The server keeps track of who is logged in and gives the browser a cookie
// that scripts can't read. The password is never stored here.
const fetchSession = (options) =>
  fetch(`${getAppRoot()}/session`, { cache: 'no-store', ...options });

const unexpectedResponse = (response) =>
  new Error(`Unexpected response from the session check: ${response.status}`);

export const AuthManager = {
  /**
   * False when there is no login to end, e.g. if the server doesn't require a
   * password. Set by `isLoggedIn()`.
   */
  canLogOut: false,

  /**
   * @return {Promise<boolean>} true if the server accepts our requests
   */
  async isLoggedIn() {
    const response = await fetchSession();
    if (response.status === 401) {
      return false;
    }
    if (!response.ok) {
      throw unexpectedResponse(response);
    }
    const { can_log_out } = await response.json();
    this.canLogOut = can_log_out;
    return true;
  },

  /**
   * @param {string} username
   * @param {string} password
   * @return {Promise<'ok' | 'incorrect' | 'blocked'>}
   */
  async logIn(username, password) {
    // btoa() only accepts Latin-1, and the server compares UTF-8 bytes.
    const utf8 = new TextEncoder().encode(`${username}:${password}`);
    const response = await fetchSession({
      headers: {
        Authorization: `Basic ${btoa(String.fromCodePoint(...utf8))}`,
      },
      method: 'POST',
    });
    if (response.ok) {
      return 'ok';
    }
    if (response.status === 401) {
      return 'incorrect';
    }
    if (response.status === 403) {
      return 'blocked';
    }
    throw unexpectedResponse(response);
  },

  async logOut() {
    await fetchSession({ method: 'DELETE' });
    this.redirectToLogin();
  },

  redirectToLogin() {
    globalThis.location.href = `${getAppRoot()}/login/index.html`;
  },
};
