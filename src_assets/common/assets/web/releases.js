/**
 * @file This build's releases on GitHub.
 */
import { githubRepo } from './branding'

const CACHE_KEY = `sunshine-releases:${githubRepo}`
// GitHub allows 60 requests an hour from one address without a login
const CACHE_LIFETIME = 60 * 60 * 1000

/**
 * Read the releases remembered in this browser.
 *
 * @returns {object[]|null} The releases, or null when there are none or they are too old.
 */
function readCache() {
  try {
    const cached = JSON.parse(localStorage.getItem(CACHE_KEY))
    const age = Date.now() - cached.time
    return age >= 0 && age < CACHE_LIFETIME ? cached.releases : null
  } catch {
    return null
  }
}

/**
 * Get the project's published releases, newest first. They are remembered for an hour.
 *
 * @returns {Promise<object[]>} Each release's `tag_name`, `name`, `html_url` and whether it is a `prerelease`.
 */
export async function getReleases() {
  if (!githubRepo) {
    return []
  }
  const cached = readCache()
  if (cached) {
    return cached
  }

  const response = await fetch(`https://api.github.com/repos/${githubRepo}/releases`)
  if (!response.ok) {
    throw new Error(`GitHub answered ${response.status}`)
  }
  const releases = (await response.json())
    .filter((release) => !release.draft)
    .map(({ tag_name, name, html_url, prerelease }) => ({ tag_name, name, html_url, prerelease }))
  try {
    localStorage.setItem(CACHE_KEY, JSON.stringify({ time: Date.now(), releases }))
  } catch {
    // Without storage, the next page asks again
  }
  return releases
}

/**
 * Tell whether a version names a release, unlike a local build's, which names its branch and build time.
 *
 * @param {string} version - Version the build shows.
 * @returns {boolean} True for a version such as `1.8.0` or `v1.8.0`.
 */
export function isReleaseVersion(version) {
  return /^v?\d+\.\d+\.\d+$/.test(version || '')
}
