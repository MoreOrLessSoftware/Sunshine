import { notifyKey } from './Notification.vue'
import { reportNetworkError } from './server_status'

/**
 * The set of error messages that indicate a CSRF validation failure.
 */
const CSRF_ERRORS = new Set(['Missing CSRF token', 'Invalid CSRF token', 'CSRF token expired'])

/**
 * Pick where to go after logging in, refusing addresses outside this web UI.
 *
 * @param {string|null} next - The requested page, from the login page's address.
 * @param {string} origin - This web UI's origin.
 * @returns {string} A path on this origin.
 */
export function safeNextUrl(next, origin) {
  if (!next?.startsWith('/')) {
    return '/'
  }
  try {
    const url = new URL(next, origin)
    return url.origin === origin ? url.pathname + url.search + url.hash : '/'
  } catch {
    return '/'
  }
}

/**
 * Go to the login page, returning to the current page afterwards.
 */
export function goToLogin() {
  const { pathname, search, hash } = globalThis.location
  globalThis.location.assign('/login?next=' + encodeURIComponent(pathname + search + hash))
}

/**
 * Wrapper around the native fetch that automatically detects CSRF errors
 * (HTTP 400 with a known CSRF error message) and displays a notification,
 * has the connection checked when a request gets no answer, and goes to the
 * login page when the session has ended.
 *
 * @param {string} url - The URL to fetch.
 * @param {RequestInit} [options] - Standard fetch options.
 * @returns {Promise<Response>} The fetch Response.
 */
export async function apiFetch(url, options) {
  let response
  try {
    response = await fetch(url, options)
  } catch (error) {
    // No answer at all: Sunshine may have stopped or be restarting
    if (error?.name !== 'AbortError') {
      reportNetworkError()
    }
    throw error
  }

  if (response.status === 401) {
    goToLogin()
  }

  if (response.status === 400) {
    let body = null
    try {
      body = await response.clone().json()
    } catch (e) {
      console.debug('apiFetch: response body is not JSON', e)
    }

    if (body && CSRF_ERRORS.has(body.error)) {
      notifyKey.error('_common.csrf_error_desc', '_common.csrf_error')
    }
  }

  return response
}
