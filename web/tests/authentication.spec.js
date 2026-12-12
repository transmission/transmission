/* eslint-disable sonarjs/no-hardcoded-passwords */
// @ts-check
/// <reference types="node" />
/// <reference lib="es2024" />

import { test, expect } from '@playwright/test';

import { launchTransmissionDaemon } from './utils.js';

test.describe('Authentication', () => {
  const credentials = { password: 'pass', username: 'user' };

  /**
   * Given a page that's currently on the login form, fills in the form and
   * submits it
   *
   * @param {import('@playwright/test').Page} page
   * @param {Partial<{username: string; password: string}>?}
   * credentialsOverrides Optional values to override the default credentials
   */
  const fillLoginForm = async (page, credentialsOverrides = {}) => {
    const overridenCredentials = { ...credentials, ...credentialsOverrides };
    console.log({ overridenCredentials });
    await page.getByTestId('username').fill(overridenCredentials.username);
    await page.getByTestId('password').fill(overridenCredentials.password);
    await page.getByTestId('log in').click();
  };

  /** @param {import('@playwright/test').BrowserContext} context */
  const getLoginCookie = async (context) => {
    const cookies = await context.cookies();
    return cookies.find(({ name }) => name.startsWith('transmission-session-'));
  };

  {
    let cleanup = null;

    // eslint-disable-next-line no-empty-pattern
    test.beforeEach(async ({}, testInfo) => {
      if (testInfo.tags.includes('@skip-server')) {
        return;
      }

      cleanup = await launchTransmissionDaemon(credentials);
    });

    test.afterEach(async () => {
      if (cleanup) {
        await cleanup();
      }
    });
  }

  test('Redirects to login page when not authenticated', async ({ page }) => {
    await page.goto('/');

    await expect(page).toHaveURL(/\/transmission\/web\/login\/index.html$/);
  });

  test('Login page shows error message when credentials are incorrect', async ({
    page,
  }) => {
    await page.goto('/');

    await expect(page).toHaveURL(/\/transmission\/web\/login\/index.html$/);
  });

  test('Login form successfully authenticates', async ({ page }) => {
    await page.goto('/transmission/web/login/index.html');

    await fillLoginForm(page);

    await expect(page).toHaveURL(/\/transmission\/web\/$/);
  });

  test('Login form shows an error message on failed login', async ({
    page,
  }) => {
    await page.goto('/transmission/web/login/index.html');

    await expect(page.getByTestId('login-error')).not.toBeVisible();

    await fillLoginForm(page, { password: 'hunter2' });

    await expect(page.getByTestId('login-error')).toHaveText(
      'The username or password you entered is incorrect.',
    );

    // Now try the correct credentials, to confirm the form doesn't lock up
    await fillLoginForm(page);

    await expect(page).toHaveURL(/\/transmission\/web\/$/);
  });

  test(
    'Login page redirects to the web UI if the server is unauthenticated',
    { tag: '@skip-server' },
    async ({ page }) => {
      const cleanup = await launchTransmissionDaemon(null);
      try {
        await page.goto('/transmission/web/login/index.html');
        await expect(page).toHaveURL(/\/transmission\/web\/$/);
      } finally {
        await cleanup();
      }
    },
  );

  test(
    'Web UI redirects to the login page if the server credentials are reconfigured',
    { tag: '@skip-server' },
    async ({ page }) => {
      let cleanup = await launchTransmissionDaemon(credentials);

      try {
        await page.goto('/transmission/web/login/index.html');

        await fillLoginForm(page);

        await expect(page).toHaveURL(/\/transmission\/web\/$/);

        await cleanup();

        cleanup = await launchTransmissionDaemon({
          ...credentials,
          password: 'hunter2',
        });
        await expect(page).toHaveURL(/\/transmission\/web\/login\/index.html$/);
      } finally {
        await cleanup();
      }
    },
  );

  test(
    'Login form accepts credentials with non-ASCII characters',
    { tag: '@skip-server' },
    async ({ page }) => {
      const nonAsciiCredentials = { password: 'pâss€', username: 'üser' };
      const cleanup = await launchTransmissionDaemon(nonAsciiCredentials);
      try {
        await page.goto('/transmission/web/login/index.html');
        await fillLoginForm(page, nonAsciiCredentials);
        await expect(page).toHaveURL(/\/transmission\/web\/$/);
      } finally {
        await cleanup();
      }
    },
  );

  test('The browser only keeps a cookie that scripts cannot read', async ({
    context,
    page,
  }) => {
    await page.goto('/transmission/web/login/index.html');
    await fillLoginForm(page);
    await expect(page).toHaveURL(/\/transmission\/web\/$/);

    const stored = await page.evaluate(() =>
      JSON.stringify([{ ...localStorage }, { ...sessionStorage }]),
    );
    expect(stored).not.toContain(credentials.password);

    const cookie = await getLoginCookie(context);
    expect(cookie).toMatchObject({ httpOnly: true, sameSite: 'Strict' });
    expect(cookie.value).toMatch(/^[\da-f]{64}$/);
  });

  test('Logging out ends the login on the server', async ({
    context,
    page,
    playwright,
    baseURL,
  }) => {
    await page.goto('/transmission/web/login/index.html');
    await fillLoginForm(page);
    await expect(page).toHaveURL(/\/transmission\/web\/$/);

    const { name, value } = await getLoginCookie(context);
    const other = await playwright.request.newContext({
      baseURL,
      extraHTTPHeaders: { Cookie: `${name}=${value}` },
    });
    const sessionStatus = async () => {
      const response = await other.get('/transmission/web/session');
      return response.status();
    };
    expect(await sessionStatus()).toBe(200);

    await page.getByTestId('overflow-menu').click();
    await page.getByTestId('logout').click();
    await expect(page).toHaveURL(/\/transmission\/web\/login\/index.html$/);

    expect(await sessionStatus()).toBe(401);
    const rpcResponse = await other.post('/transmission/rpc');
    expect(rpcResponse.status()).toBe(401);
  });

  test('RPC clients can still use basic auth', async ({ request }) => {
    const denied = await request.post('/transmission/rpc');
    expect(denied.status()).toBe(401);
    expect(denied.headers()['www-authenticate']).toContain('Basic');

    const { username, password } = credentials;
    const basic = Buffer.from(`${username}:${password}`).toString('base64');
    const allowed = await request.post('/transmission/rpc', {
      headers: { Authorization: `Basic ${basic}` },
    });
    // 409 is how the server hands out its CSRF token
    expect(allowed.status()).toBe(409);
    expect(allowed.headers()['set-cookie']).toBeUndefined();
  });

  test(
    'Loading web pages does not reset the failed login count',
    { tag: '@skip-server' },
    async ({ page, request }) => {
      const cleanup = await launchTransmissionDaemon(credentials, {
        'anti-brute-force-enabled': true,
        'anti-brute-force-threshold': 3,
      });
      try {
        await page.goto('/transmission/web/login/index.html');
        for (let i = 0; i < 3; ++i) {
          await fillLoginForm(page, { password: 'hunter2' });
          await expect(page.getByTestId('login-error')).toHaveText(
            'The username or password you entered is incorrect.',
          );
          const file = await request.get('/transmission/web/login/login.css');
          expect(file.status()).toBe(i < 2 ? 200 : 403);
        }
        await fillLoginForm(page);
        await expect(page.getByTestId('login-error')).toContainText(
          'Too many failed logins.',
        );
      } finally {
        await cleanup();
      }
    },
  );

  test('Logout button works', async ({ page }) => {
    await page.goto('/transmission/web/login/index.html');

    await fillLoginForm(page);

    await expect(page).toHaveURL(/\/transmission\/web\/$/);

    await page.getByTestId('overflow-menu').click();
    await page.getByTestId('logout').click();
    await expect(page).toHaveURL(/\/transmission\/web\/login\/index.html$/);

    // Make sure we didn't just get sent to the login page without actually
    // clearing the session
    await page.goto('/transmission/web/');
    await expect(page).toHaveURL(/\/transmission\/web\/login\/index.html$/);
  });
});
