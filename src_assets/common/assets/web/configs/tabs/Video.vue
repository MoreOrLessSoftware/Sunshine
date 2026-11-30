<script setup>
import {ref} from 'vue'
import AdapterNameSelector from './video/AdapterNameSelector.vue'
import DisplayOutputSelector from './video/DisplayOutputSelector.vue'
import DisplayDeviceOptions from "./video/DisplayDeviceOptions.vue";
import DisplayModesSettings from "./video/DisplayModesSettings.vue";

const props = defineProps([
  'platform',
  'config',
])

const config = ref(props.config)
</script>

<template>
  <div id="video" class="config-page">
    <AdapterNameSelector
        :platform="platform"
        :config="config"
    />

    <DisplayOutputSelector
      :platform="platform"
      :config="config"
    />

    <DisplayDeviceOptions
      :platform="platform"
      :config="config"
    />

    <!-- Display Modes -->
    <DisplayModesSettings
        :platform="platform"
        :config="config"
    />

    <!-- FEC Percentage -->
    <div class="mb-3">
      <label for="fec_percentage" class="form-label">{{ $t('config.fec_percentage') }}</label>
      <input type="text" class="form-control" id="fec_percentage" placeholder="20" v-model="config.fec_percentage" />
      <div class="form-text">{{ $t('config.fec_percentage_desc') }}</div>
    </div>

    <!-- Video Send Rate -->
    <div class="mb-3">
      <label for="video_send_rate" class="form-label">{{ $t('config.video_send_rate') }}</label>
      <input type="number" min="100" max="100000" class="form-control" id="video_send_rate" placeholder="800" v-model="config.video_send_rate" />
      <div class="form-text">{{ $t('config.video_send_rate_desc') }}</div>
    </div>
  </div>
</template>

<style scoped>
</style>
