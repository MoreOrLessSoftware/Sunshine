/**
 * @file Whose build this is: its project, links and the repository its releases come from. The values are set at
 * build time, see branding/README.md in the source.
 */

/* global __SUNSHINE_BRANDING__ */
const branding = __SUNSHINE_BRANDING__

/** GitHub repository as `owner/name`, or undefined when the web UI was built without branding. */
export const githubRepo = branding.githubRepo

/** The project's page on GitHub, or null. */
export const projectUrl = githubRepo ? `https://github.com/${githubRepo}` : null

export const { websiteUrl, docsUrl, discordUrl, discussionsUrl, publisherName, upstreamName, upstreamUrl } = branding

/**
 * Link a file in the repository's default branch.
 *
 * @param {string} path - Path in the repository.
 * @returns {string|null} Its address on GitHub.
 */
export function repoFileUrl(path) {
  return projectUrl && `${projectUrl}/blob/HEAD/${path}`
}

/**
 * Link a page of the documentation, on the documentation site if there is one and otherwise on GitHub.
 *
 * @param {string} name - File name in the docs folder, without its extension.
 * @param {boolean} released - Whether to link the released version's documentation rather than the newest.
 * @returns {string|null} The page's address.
 */
export function docsPageUrl(name, released = true) {
  if (!docsUrl) {
    return repoFileUrl(`docs/${name}.md`)
  }
  return `${docsUrl}/${released ? 'latest' : 'master'}/md_docs_2${name.replaceAll('_', '__')}.html`
}
