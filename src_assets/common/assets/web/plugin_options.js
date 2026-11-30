/**
 * @file plugin_options.js
 * @brief Plugin option helpers shared by the Plugins and Configuration pages.
 */
import { apiFetch } from './fetch_utils'

/**
 * Describe an option's default value for its hint text, or return an empty string when there is nothing to show.
 *
 * @param {object} i18n The global i18n instance.
 * @param {object} option Option from `/api/plugins`.
 * @returns {string} The default value as text.
 */
export function defaultText(i18n, option) {
  switch (option.type) {
    case 'boolean':
      return i18n.t(option.default ? 'plugins.default_on' : 'plugins.default_off');
    case 'choice':
      return option.choices.find((c) => c.value === option.default)?.label ?? String(option.default);
    default:
      return option.default === '' || option.default === null || option.default === undefined ? '' : String(option.default);
  }
}

/**
 * Build an option's hint: its description followed by its default value.
 *
 * @param {object} i18n The global i18n instance.
 * @param {object} option Option from `/api/plugins`.
 * @returns {string} The hint, or an empty string for none.
 */
export function hintText(i18n, option) {
  const text = defaultText(i18n, option);
  const parts = [option.description, text ? i18n.t('plugins.default_value', {value: text}) : ''];
  return parts.filter(Boolean).join(' ');
}

/**
 * Whether a draft of a plugin's options differs from its saved values.
 *
 * @param {object|null|undefined} draft The edited values, by option ID.
 * @param {object} config The saved values, by option ID.
 * @returns {boolean} Whether anything changed.
 */
export function isDraftDirty(draft, config) {
  return !!draft && Object.keys(config).some((key) => draft[key] !== config[key]);
}

/**
 * Copy a draft for saving, putting fields left empty back to their default value.
 *
 * @param {object} plugin Plugin from `/api/plugins`.
 * @param {object} draft The edited values, by option ID.
 * @returns {object} The values to save.
 */
export function optionsToSave(plugin, draft) {
  const options = {...draft};
  for (const option of plugin.options) {
    const value = options[option.id];
    if (value === '' || value === null || value === undefined || (typeof value === 'number' && Number.isNaN(value))) {
      options[option.id] = option.default;
    }
  }
  return options;
}

/**
 * Fetch the plugin options each client overrides, and the clients' names.
 *
 * @returns {Promise<{clients: object, clientNames: object}>} Overrides by client UUID, and names by client UUID.
 */
export async function fetchClientPluginOptions() {
  const [overrides, list] = await Promise.all([
    apiFetch('./api/clients/plugin-options', {method: 'GET'}),
    apiFetch('./api/clients/list', {method: 'GET'}),
  ]);
  if (!overrides.ok || !list.ok) {
    throw new Error(`HTTP ${overrides.ok ? list.status : overrides.status}`);
  }
  const clients = (await overrides.json()).clients || {};
  const named = (await list.json()).named_certs || [];
  return {clients, clientNames: Object.fromEntries(named.map((client) => [client.uuid, client.name]))};
}

/**
 * Read the plugin options an application overrides from its entry in `/api/apps`.
 *
 * @param {object} app Application from `/api/apps`.
 * @returns {object} Overridden options by plugin ID.
 */
export function appPluginOptions(app) {
  return app['plugin-options'] && typeof app['plugin-options'] === 'object' ? app['plugin-options'] : {};
}

/**
 * Fetch the plugin options each application overrides.
 *
 * @returns {Promise<Array<{name: string, pluginOptions: object}>>} One entry per application.
 */
export async function fetchAppPluginOptions() {
  const response = await apiFetch('./api/apps', {method: 'GET'});
  if (!response.ok) {
    throw new Error(`HTTP ${response.status}`);
  }
  const body = await response.json();
  return (body.apps || []).map((app) => ({name: app.name, pluginOptions: appPluginOptions(app)}));
}

/**
 * Save a plugin's options.
 *
 * @param {object} plugin Plugin from `/api/plugins`.
 * @param {object} options The values to save, by option ID.
 * @returns {Promise<{ok: boolean, applying: boolean, error: string|null}>} Whether it saved, whether the plugin's
 *          apply script is now running, and the server's error when it didn't save.
 */
export async function postPluginOptions(plugin, options) {
  try {
    const response = await apiFetch('./api/plugins/config', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({id: plugin.id, options}),
    });
    const result = await response.json();
    if (!response.ok || result.status !== true) {
      return {ok: false, applying: false, error: result.error || null};
    }
    return {ok: true, applying: !!result.applying, error: null};
  } catch (error) {
    console.error('Failed to save plugin options', error);
    return {ok: false, applying: false, error: null};
  }
}
