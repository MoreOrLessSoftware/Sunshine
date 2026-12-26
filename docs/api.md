# API

Sunshine has a RESTful API which can be used to interact with the service.

Unless otherwise specified, authentication is required for all API calls. You can authenticate using
basic authentication with the admin username and password, unless
[webui_basic_auth](configuration.md#webui_basic_auth) is disabled.

Browsers log in through `POST /api/login` instead, which sets a session cookie. A request without a valid login gets
`401 Unauthorized`, and an address with repeated failed logins gets `429 Too Many Requests` with a `Retry-After` header.

## CSRF Protection

State-changing API endpoints (POST, DELETE) are protected against Cross-Site Request Forgery (CSRF) attacks.

**For Web Browsers:**
- Requests from the web UI itself, and from origins in `csrf_allowed_origins`, are automatically allowed
- Cross-origin requests require a CSRF token

**For Non-Browser Applications:**
- Non-browser clients (e.g. `curl`, scripts, custom apps) are **exempt** from CSRF protection
- CSRF attacks require a browser to silently attach credentials to a cross-origin request — this threat
  does not apply to non-browser clients that explicitly provide credentials with every request
- Requests with no `Origin` or `Referer` header (as is typical for non-browser clients) are automatically
  allowed without a CSRF token

**Example (browser-equivalent cross-origin request):**
```bash
# Get CSRF token
curl -u user:pass https://localhost:47990/api/csrf-token

# Use token in request
curl -u user:pass -H "X-CSRF-Token: your_token_here" \
  -X POST https://localhost:47990/api/restart
```

@htmlonly
<script src="api.js"></script>
@endhtmlonly

## GET /api/csrf-token
@copydoc confighttp::getCSRFToken()

## GET /api/certificate
@copydoc confighttp::getCertificate()

## POST /api/certificate/trust
@copydoc confighttp::setCertificateTrust()

## POST /api/login
@copydoc confighttp::login()

## POST /api/logout
@copydoc confighttp::logout()

## GET /api/apps
@copydoc confighttp::getApps()

## POST /api/apps
@copydoc confighttp::saveApp()

## POST /api/apps/close
@copydoc confighttp::closeApp()

## POST /api/apps/plugins
@copydoc confighttp::saveAppPlugins()

## DELETE /api/apps/{index}
@copydoc confighttp::deleteApp()

## GET /api/browse
@copydoc confighttp::browseDirectory()

## GET /api/clients/list
@copydoc confighttp::getClients()

## GET /api/clients/plugin-options
@copydoc confighttp::getClientPluginOptions()

## POST /api/clients/plugin-options
@copydoc confighttp::saveClientPluginOptions()

## POST /api/clients/unpair
@copydoc confighttp::unpair()

## POST /api/clients/unpair-all
@copydoc confighttp::unpairAll()

## POST /api/clients/update
@copydoc confighttp::updateClient()

## GET /api/config
@copydoc confighttp::getConfig()

## GET /api/configLocale
@copydoc confighttp::getLocale()

## POST /api/config
@copydoc confighttp::saveConfig()

## GET /api/covers/{index}
@copydoc confighttp::getCover()

## POST /api/covers/upload
@copydoc confighttp::uploadCover()

## GET /api/logs
@copydoc confighttp::getLogs()

## POST /api/password
@copydoc confighttp::savePassword()

## POST /api/pin
@copydoc confighttp::savePin()

## GET /api/plugins
@copydoc confighttp::getPlugins()

## POST /api/plugins/action
@copydoc confighttp::runPluginAction()

## POST /api/plugins/check-updates
@copydoc confighttp::checkPluginUpdates()

## GET /api/plugins/choices
@copydoc confighttp::getPluginChoices()

## GET /api/plugins/notices
@copydoc confighttp::getPluginNotices()

## GET /api/plugins/status
@copydoc confighttp::getPluginStatus()

## POST /api/plugins/config
@copydoc confighttp::savePluginConfig()

## POST /api/plugins/import
@copydoc confighttp::importPlugin()

## POST /api/plugins/install
@copydoc confighttp::installPlugin()

## GET /api/plugins/guide
@copydoc confighttp::getPluginGuide()

## GET /api/plugins/log
@copydoc confighttp::getPluginLog()

## GET /api/plugins/panel
@copydoc confighttp::getPluginPanel()

## GET /api/plugins/proxy
@copydoc confighttp::proxyPluginRequest()

## POST /api/plugins/rescan
@copydoc confighttp::rescanPlugins()

## POST /api/plugins/uninstall
@copydoc confighttp::uninstallPlugin()

## POST /api/plugins/update
@copydoc confighttp::updatePlugin()

## POST /api/plugins/use-bundled
@copydoc confighttp::useBundledPlugin()

## GET /api/restore-displays
@copydoc confighttp::restoreDisplays()

## POST /api/restore-displays
@copydoc confighttp::restoreDisplays()

## POST /api/reset-display-device-persistence
@copydoc confighttp::resetDisplayDevicePersistence()

## POST /api/reset-portal-token
@copydoc confighttp::resetPortalToken()

## POST /api/restart
@copydoc confighttp::restart()

<div class="section_buttons">

| Previous                                    |                                  Next |
|:--------------------------------------------|--------------------------------------:|
| [Performance Tuning](performance_tuning.md) | [Troubleshooting](troubleshooting.md) |

</div>

<details style="display: none;">
  <summary></summary>
  [TOC]
</details>
