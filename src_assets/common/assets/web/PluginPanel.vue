<script setup>
/**
 * A plugin's panel: a page from its folder, such as a live view of a service it runs. A panel whose manifest sets
 * `fit` grows and shrinks with its content.
 */
import { onBeforeUnmount, ref } from 'vue'

const props = defineProps({
  plugin: {
    type: Object,
    required: true
  }
});

// Measured height of a panel that fits its content, or null to use the manifest's
const fittedHeight = ref(null);
let observer = null;

/**
 * Size the frame to its content, and again whenever the content changes size. Panels are served from this origin,
 * so their document can be measured.
 *
 * @param {HTMLIFrameElement} frame The panel's frame.
 */
function fit(frame) {
  observer?.disconnect();
  observer = null;
  let doc;
  try {
    doc = frame.contentDocument;
  } catch {
    return;  // not reachable, so it keeps its height
  }
  if (!doc?.documentElement) {
    return;
  }
  // The frame's border is part of its height
  const border = frame.offsetHeight - frame.clientHeight;
  observer = new ResizeObserver(() => {
    const height = Math.ceil(doc.documentElement.getBoundingClientRect().height);
    if (height > 0) {
      fittedHeight.value = height + border;
    }
  });
  observer.observe(doc.documentElement);
}

onBeforeUnmount(() => observer?.disconnect());
</script>

<template>
  <iframe class="plugin-panel border rounded w-100"
          :src="'./api/plugins/panel?id=' + encodeURIComponent(plugin.id)"
          :style="{height: (fittedHeight || plugin.panel.height) + 'px'}"
          :scrolling="fittedHeight ? 'no' : null"
          @load="plugin.panel.fit && fit($event.target)"
          :title="$t('plugins.panel_title', {name: plugin.name})"></iframe>
</template>
