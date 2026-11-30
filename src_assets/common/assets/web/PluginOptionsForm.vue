<script setup>
/**
 * The fields of a plugin's options, editing a draft of their values.
 *
 * `overrides` holds what applications and clients override, so each option can name them:
 * `{apps: [{name, pluginOptions}], clients: {<uuid>: {<plugin id>: {options}}}, clientNames: {<uuid>: name}}`.
 *
 * The default slot follows the fields, for buttons such as Save.
 */
import { computed, inject } from 'vue'
import { Layers } from '@lucide/vue'
import PluginChoiceSelect from './PluginChoiceSelect.vue'
import { defaultText, hintText } from './plugin_options'

const draft = defineModel({ type: Object, required: true });
const props = defineProps({
  plugin: {
    type: Object,
    required: true
  },
  overrides: {
    type: Object,
    default: () => ({apps: [], clients: {}, clientNames: {}})
  },
  idPrefix: {
    type: String,
    default: 'opt'
  }
});

const i18n = inject('i18n');

function controlId(option) {
  return `${props.idPrefix}-${props.plugin.id}-${option.id}`;
}

/**
 * The names of the applications, then the clients, that override an option.
 */
function overriders(option) {
  const overrides = (options) => Object.hasOwn(options || {}, option.id);
  const apps = (props.overrides.apps || [])
    .filter((app) => overrides(app.pluginOptions[props.plugin.id]))
    .map((app) => app.name);
  const clients = Object.entries(props.overrides.clients || {})
    .filter(([, entry]) => overrides(entry[props.plugin.id]?.options))
    .map(([uuid]) => props.overrides.clientNames?.[uuid] || i18n.t('troubleshooting.unpair_single_unknown'));
  return [...apps, ...clients];
}

/**
 * How many applications and clients override the plugin's options, or an empty string for none.
 */
const summary = computed(() => {
  const apps = (props.overrides.apps || []).filter((app) => Object.keys(app.pluginOptions[props.plugin.id] || {}).length > 0);
  const clients = Object.values(props.overrides.clients || {})
    .filter((entry) => Object.keys(entry[props.plugin.id]?.options || {}).length > 0);
  if (apps.length === 0 && clients.length === 0) {
    return '';
  }
  return i18n.t('plugins.overridden_by', {
    apps: i18n.t('plugins.overridden_apps', {count: apps.length}, apps.length),
    clients: i18n.t('plugins.overridden_clients', {count: clients.length}, clients.length),
  });
});
</script>

<template>
  <div class="plugin-options">
    <div class="form-text mb-2" v-if="summary">{{ summary }}</div>
    <!-- Each option is an .mb-3 block, as the Configuration page's search shows and hides those -->
    <div class="row gx-3">
      <div class="col-12 col-md-6 mb-3" v-for="option in plugin.options" :key="option.id">
        <template v-if="option.type === 'boolean'">
          <div class="form-check form-switch">
            <input class="form-check-input" type="checkbox" role="switch"
                   :id="controlId(option)" v-model="draft[option.id]">
            <label class="form-check-label" :for="controlId(option)">{{ option.label }}</label>
          </div>
        </template>
        <template v-else>
          <label class="form-label" :for="controlId(option)">{{ option.label }}</label>
          <PluginChoiceSelect v-if="option.type === 'choice'" :plugin="plugin" :option="option"
                              :id="controlId(option)" v-model="draft[option.id]"></PluginChoiceSelect>
          <input v-else-if="option.type === 'number'" type="number" class="form-control"
                 :id="controlId(option)" v-model.number="draft[option.id]"
                 :min="option.min" :max="option.max" :step="option.step ?? 'any'"
                 :placeholder="defaultText(i18n, option)">
          <input v-else type="text" class="form-control"
                 :id="controlId(option)" v-model="draft[option.id]"
                 :placeholder="defaultText(i18n, option)">
        </template>
        <div class="form-text" v-if="hintText(i18n, option)">{{ hintText(i18n, option) }}</div>
        <div class="form-text plugin-overridden" v-if="overriders(option).length">
          <Layers :size="14" class="icon"></Layers>
          {{ $t('plugins.overridden_option', {names: overriders(option).join(', ')}) }}
        </div>
      </div>
    </div>
    <slot></slot>
  </div>
</template>
