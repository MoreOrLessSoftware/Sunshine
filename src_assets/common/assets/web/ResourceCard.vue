<template>
    <div class="card">
        <div class="card-body">
            <h2>{{ $t('resource_card.resources') }}</h2>
            <div class="d-flex flex-wrap gap-2 mt-4">
                <a class="btn btn-primary" v-if="projectUrl" :href="projectUrl" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  {{ $t('resource_card.github_project') }}
                </a>
                <a class="btn btn-success" v-if="websiteUrl" :href="websiteUrl" target="_blank">
                  <Globe :size="18" class="icon"></Globe>
                  {{ $t('resource_card.website', {name: publisherName}) }}
                </a>
                <a class="btn btn-info" v-if="documentationUrl" :href="documentationUrl" target="_blank">
                  <BookOpen :size="18" class="icon"></BookOpen>
                  {{ $t('resource_card.documentation') }}
                </a>
                <a class="btn btn-primary" v-if="discordUrl" :href="discordUrl" target="_blank">
                  <SimpleIcon icon="Discord" :size="18" class="icon"></SimpleIcon>
                  Discord
                </a>
                <a class="btn btn-secondary" v-if="discussionsUrl" :href="discussionsUrl" target="_blank">
                  <SimpleIcon icon="GitHub" :size="18" class="icon"></SimpleIcon>
                  {{ $t('resource_card.github_discussions') }}
                </a>
            </div>
        </div>
    </div>
    <!-- Legal -->
    <div class="card mt-4">
        <div class="card-body">
            <h2>{{ $t('resource_card.legal') }}</h2>
            <p>{{ $t('resource_card.legal_desc') }}</p>
            <div class="d-flex flex-wrap gap-2 mt-4" v-if="projectUrl">
                <a class="btn btn-danger" :href="licenseUrl" target="_blank">
                  <FileText :size="18" class="icon"></FileText>
                  {{ $t('resource_card.license') }}
                </a>
                <a class="btn btn-danger" :href="noticeUrl" target="_blank">
                  <AlertCircle :size="18" class="icon"></AlertCircle>
                  {{ $t('resource_card.third_party_notice') }}
                </a>
            </div>
            <p class="text-body-secondary small mt-3 mb-0" v-if="upstreamName">
              {{ $t('resource_card.based_on') }}
              <a :href="upstreamUrl" target="_blank">{{ upstreamName }}</a>
            </p>
        </div>
    </div>
</template>

<script>
import {
  AlertCircle,
  BookOpen,
  FileText,
  Globe,
} from '@lucide/vue'
import SimpleIcon from './SimpleIcon.vue'
import {
  discordUrl,
  discussionsUrl,
  docsUrl,
  projectUrl,
  publisherName,
  repoFileUrl,
  upstreamName,
  upstreamUrl,
  websiteUrl,
} from './branding'

export default {
  props: {
    installedVersionNotStable: {
      type: Boolean,
      default: false
    }
  },
  components: {
    SimpleIcon,
    AlertCircle,
    BookOpen,
    FileText,
    Globe,
  },
  data() {
    return {
      discordUrl,
      discussionsUrl,
      licenseUrl: repoFileUrl('LICENSE'),
      noticeUrl: repoFileUrl('NOTICE'),
      projectUrl,
      publisherName,
      upstreamName,
      upstreamUrl,
      websiteUrl,
    }
  },
  computed: {
    documentationUrl() {
      return docsUrl ? `${docsUrl}/${this.installedVersionNotStable ? 'master' : 'latest'}/` : null
    }
  }
}
</script>
