<template>
  <div class="card relative">
    <span class="restart-chip absolute top-4 right-4 z-10">{{
      t("restart_required")
    }}</span>
    <div class="card-header pr-28">
      <h2 class="card-title flex items-center gap-2">
        {{ t("translate_title") }}
        <span class="badge badge-experiment text-xs">{{
          t("experimental")
        }}</span>
      </h2>
      <p class="card-description">{{ t("translate_desc") }}</p>
    </div>
    <div class="card-content space-y-0">
      <div class="setting-row">
        <div class="setting-label-group">
          <label class="setting-label">{{ t("translate_enabled") }}</label>
        </div>
        <div
          :class="['switch-track', settings.translate_enabled ? 'on' : 'off']"
          @click="toggle('translate_enabled')"
          role="switch"
          :aria-checked="settings.translate_enabled">
          <span class="switch-thumb"></span>
        </div>
      </div>

      <template v-if="settings.translate_enabled">
        <div class="setting-row">
          <div class="setting-label-group">
            <label class="setting-label">{{ t("translate_provider") }}</label>
          </div>
          <div class="w-64">
            <CustomSelect
              v-model="settings.translate_provider"
              :options="providerOptions"
              @change="() => saveNow()" />
          </div>
        </div>

        <div class="setting-row">
          <div class="setting-label-group">
            <label class="setting-label">{{ t("translate_fallback") }}</label>
          </div>
          <div
            :class="['switch-track', settings.translate_fallback ? 'on' : 'off']"
            @click="toggle('translate_fallback')"
            role="switch"
            :aria-checked="settings.translate_fallback">
            <span class="switch-thumb"></span>
          </div>
        </div>

        <div
          v-if="settings.translate_provider === 'custom'"
          class="setting-row">
          <div class="setting-label-group">
            <label class="setting-label">{{ t("translate_api_key") }}</label>
            <p class="setting-desc">{{ t("translate_api_key_desc") }}</p>
          </div>
          <div class="w-80 max-w-full">
            <input
              v-model="settings.translate_api_key"
              @input="saveDebounced"
              @blur="saveNow"
              class="input"
              autocomplete="off" />
          </div>
        </div>

        <template v-if="settings.translate_provider === 'ai'">
          <div class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_ai_url") }}</label>
              <p class="setting-desc">{{ t("translate_ai_url_desc") }}</p>
            </div>
            <div class="w-96 max-w-full">
              <input
                v-model="settings.translate_ai_url"
                @input="saveDebounced"
                @blur="saveNow"
                class="input" />
            </div>
          </div>
          <div class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_api_key") }}</label>
              <p class="setting-desc">{{ t("translate_api_key_desc") }}</p>
            </div>
            <div class="w-80 max-w-full">
              <input
                v-model="settings.translate_api_key"
                @input="saveDebounced"
                @blur="saveNow"
                class="input"
                autocomplete="off" />
            </div>
          </div>
          <div class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_ai_model") }}</label>
              <p class="setting-desc">{{ t("translate_ai_model_desc") }}</p>
            </div>
            <div class="w-64 max-w-full">
              <input
                v-model="settings.translate_ai_model"
                @input="saveDebounced"
                @blur="saveNow"
                class="input" />
            </div>
          </div>
        </template>

        <template v-if="settings.translate_provider === 'custom'">
          <div class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_custom_url") }}</label>
              <p class="setting-desc">{{ t("translate_custom_url_desc") }}</p>
            </div>
            <div class="w-96 max-w-full">
              <input
                v-model="settings.translate_custom_url"
                @input="saveDebounced"
                @blur="saveNow"
                class="input" />
            </div>
          </div>
          <div class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_custom_method") }}</label>
              <p class="setting-desc">{{ t("translate_custom_method_desc") }}</p>
            </div>
            <div class="w-32">
              <CustomSelect
                v-model="settings.translate_custom_method"
                :options="methodOptions"
                @change="() => saveNow()" />
            </div>
          </div>
          <div class="setting-row !items-start">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_custom_headers") }}</label>
              <p class="setting-desc">{{ t("translate_custom_headers_desc") }}</p>
            </div>
            <div class="w-96 max-w-full">
              <textarea
                v-model="settings.translate_custom_headers"
                @input="saveDebounced"
                @blur="saveNow"
                class="input !h-auto min-h-[4.5rem] py-2 font-mono text-xs"
                rows="3"
                spellcheck="false"></textarea>
            </div>
          </div>
          <div class="setting-row !items-start">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_custom_body") }}</label>
              <p class="setting-desc">{{ t("translate_custom_body_desc") }}</p>
            </div>
            <div class="w-96 max-w-full">
              <textarea
                v-model="settings.translate_custom_body"
                @input="saveDebounced"
                @blur="saveNow"
                class="input !h-auto min-h-[4.5rem] py-2 font-mono text-xs"
                rows="3"
                spellcheck="false"></textarea>
            </div>
          </div>
          <div class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_custom_result_path") }}</label>
              <p class="setting-desc">{{ t("translate_custom_result_path_desc") }}</p>
            </div>
            <div class="w-80 max-w-full">
              <input
                v-model="settings.translate_custom_result_path"
                @input="saveDebounced"
                @blur="saveNow"
                class="input font-mono text-xs" />
            </div>
          </div>
        </template>

        <div
          v-if="
            settings.translate_provider === 'custom' ||
            settings.translate_provider === 'ai'
          ">
          <div class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_use_cors_proxy") }}</label>
            </div>
            <div
              :class="[
                'switch-track',
                settings.translate_use_cors_proxy ? 'on' : 'off',
              ]"
              @click="toggle('translate_use_cors_proxy')"
              role="switch"
              :aria-checked="settings.translate_use_cors_proxy">
              <span class="switch-thumb"></span>
            </div>
          </div>
          <div v-if="settings.translate_use_cors_proxy" class="setting-row">
            <div class="setting-label-group">
              <label class="setting-label">{{ t("translate_cors_proxy_url") }}</label>
              <p class="setting-desc">{{ t("translate_cors_proxy_url_desc") }}</p>
            </div>
            <div class="w-96 max-w-full">
              <input
                v-model="settings.translate_cors_proxy_url"
                @input="saveDebounced"
                @blur="saveNow"
                class="input font-mono text-xs"
                placeholder="https://corsproxy.io/?url={url}" />
            </div>
          </div>
        </div>
      </template>
    </div>
  </div>
</template>

<script setup>
import { computed, onBeforeUnmount } from "vue";
import { t } from "../../i18n.js";
import { useStore } from "../../store.js";
import CustomSelect from "../CustomSelect.vue";

const { settings, saveSettings, toggle } = useStore();

const providerOptions = computed(() => [
  { value: "microsoft", label: t("translate_provider_microsoft") },
  { value: "bilibili", label: t("translate_provider_bilibili") },
  { value: "mymemory", label: t("translate_provider_mymemory") },
  { value: "custom", label: t("translate_provider_custom") },
  { value: "ai", label: t("translate_provider_ai") },
]);
const methodOptions = computed(() => [
  { value: "GET", label: "GET" },
  { value: "POST", label: "POST" },
]);

// Every edit persists immediately (debounced while typing, flushed on blur).
let saveTimer = null;
function saveNow() {
  if (saveTimer) {
    clearTimeout(saveTimer);
    saveTimer = null;
  }
  saveSettings();
}
function saveDebounced() {
  if (saveTimer) clearTimeout(saveTimer);
  saveTimer = setTimeout(() => {
    saveTimer = null;
    saveSettings();
  }, 100);
}
onBeforeUnmount(() => {
  if (saveTimer) {
    clearTimeout(saveTimer);
    saveTimer = null;
    saveSettings();
  }
});
</script>
