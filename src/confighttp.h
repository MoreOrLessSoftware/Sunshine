/**
 * @file src/confighttp.h
 * @brief Declarations for the Web UI Config HTTP server.
 */
#pragma once

// standard includes
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// lib includes
#include <nlohmann/json.hpp>
#include <Simple-Web-Server/server_https.hpp>

// local includes
#include "thread_safe.h"

/**
 * @def WEB_DIR
 * @brief Macro for WEB DIR.
 */
#define WEB_DIR SUNSHINE_ASSETS_DIR "/web/"

namespace confighttp {
  constexpr auto PORT_HTTPS = 1;  ///< GameStream port offset for port https.

  // Type aliases for HTTPS server components
  using https_server_t = SimpleWeb::Server<SimpleWeb::HTTPS>;
  using resp_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response>;
  using req_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request>;

  // Main server start function
  void start();

  void print_req(const req_https_t &request);
  void send_response(const resp_https_t &response, const nlohmann::json &output_tree);
  void send_response(const resp_https_t &response, const nlohmann::json &output_tree, const SimpleWeb::CaseInsensitiveMultimap &extra_headers);
  void send_unauthorized(const resp_https_t &response, const req_https_t &request);
  void send_redirect(const resp_https_t &response, const req_https_t &request, const char *path);

  /**
   * @brief Name of the cookie that holds the Web UI session token.
   *
   * The port is part of the name so that two Sunshine instances on one host keep separate logins.
   *
   * @return The cookie name.
   */
  std::string session_cookie_name();

  /**
   * @brief Get the session token the browser sent.
   *
   * @param request The HTTP request object.
   * @return The token, when the session cookie is present.
   */
  std::optional<std::string> request_session_token(const req_https_t &request);

  /**
   * @brief Get the id of the valid session the browser sent, marking it used.
   *
   * @param request The HTTP request object.
   * @return The session id, when the cookie names a session that has not ended.
   */
  std::optional<std::string> request_session_id(const req_https_t &request);

  /**
   * @brief Tell whether a request is the browser loading a page, as opposed to a script or `fetch` call.
   *
   * @param request The HTTP request object.
   * @return True for `Sec-Fetch-Mode: navigate`, or without that header, an `Accept` that includes `text/html`.
   */
  bool is_navigation(const req_https_t &request);

  /**
   * @brief Split an HTTP Basic `Authorization` header into username and password.
   *
   * @param header The header value.
   * @return Username and password, when the header is well formed and the password is not empty.
   */
  std::optional<std::pair<std::string, std::string>> parse_basic_auth(std::string_view header);

  /**
   * @brief Send the browser to the login page, which returns it to the requested page afterwards.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void send_login_redirect(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Send 429 Too Many Requests after repeated failed logins.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param retry_after How long the client must wait.
   */
  void send_too_many_requests(const resp_https_t &response, const req_https_t &request, std::chrono::seconds retry_after);
  bool authenticate(const resp_https_t &response, const req_https_t &request);
  void not_found(const resp_https_t &response, const req_https_t &request, const std::string &error_message = "Not Found");
  void bad_request(const resp_https_t &response, const req_https_t &request, const std::string &error_message = "Bad Request");
  /**
   * @brief Check content type.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   * @param contentType Expected HTTP content type.
   * @return True when the request passes validation and processing may continue.
   */
  bool check_content_type(const resp_https_t &response, const req_https_t &request, const std::string_view &contentType);
  std::string generate_csrf_token(const std::string &client_id);
  /**
   * @brief Validate CSRF token.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   * @param client_id Client identifier used to look up the CSRF token.
   * @return True when the request passes validation and processing may continue.
   */
  bool validate_csrf_token(const resp_https_t &response, const req_https_t &request, const std::string &client_id);
  std::string get_client_id(const req_https_t &request);
  /**
   * @brief Check app index.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   * @param index Zero-based index of the item being addressed.
   * @return True when the request passes validation and processing may continue.
   */
  bool check_app_index(const resp_https_t &response, const req_https_t &request, int index);
  void getPage(const resp_https_t &response, const req_https_t &request, const char *html_file, bool require_auth = true, bool redirect_if_username = false);
  void getAsset(const resp_https_t &response, const req_https_t &request);
  void browseDirectory(const resp_https_t &response, const req_https_t &request);
  void getLocale(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Return the ID this Sunshine process made when it started.
   *
   * A different ID tells the web UI that Sunshine restarted since it last checked.
   *
   * @return Random UUID, the same for the life of the process.
   */
  const std::string &boot_id();

  /**
   * @brief Report that Sunshine is running, and which process answers. This endpoint does not require a login.
   *
   * The web UI polls it to notice when Sunshine stops or restarts. It answers only addresses allowed to use the
   * web UI, and with nothing but the process's boot ID.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getHealth(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Restart Sunshine for the web UI.
   *
   * The request may name the process it means, as `{"boot_id": "<uuid>"}`; one naming an earlier process is refused
   * with 409 Conflict, as Sunshine has restarted since. Sunshine answers before it exits: a browser re-sends a request
   * whose connection closes without an answer, which would restart the next Sunshine too.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void restart(const resp_https_t &response, const req_https_t &request);
  void getCSRFToken(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Set or change the Web UI username and password.
   *
   * Ends every other login. Setting the first credentials also logs the browser in.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void savePassword(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Serve the login page, or send the browser on when it has nothing to log in to.
   *
   * Without credentials set up it goes to the welcome page; with a valid session, to the home page.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getLoginPage(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Serve the certificate authority for devices to install. This endpoint does not require a login.
   *
   * Answers 404 when the Web UI uses a certificate Sunshine did not generate.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getCaCertificate(const resp_https_t &response, const req_https_t &request);
  void getCertificate(const resp_https_t &response, const req_https_t &request);
  void setCertificateTrust(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Add the generated certificate authority to this computer's trusted roots, or take it out, as
   * `webui_trust_ca` says. It is taken out when the Web UI uses a certificate of the user's own.
   */
  void sync_certificate_trust();

  /**
   * @brief Log in with `{"username", "password", "remember"}` and set the session cookie.
   *
   * Requires a JSON body. Answers 401 for wrong credentials and 429 once an address has failed too often.
   * A password hash in an older format is replaced on success.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void login(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief End the browser's session and clear its cookie.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void logout(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief List authenticated pairing requests awaiting operator approval.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPendingPairings(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Cancel an explicitly selected pairing request.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void cancelPairing(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Apply a PIN to an explicitly selected pairing request.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void savePin(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Add or replace an application in the applications file.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void saveApp(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Set which plugins several applications opt out of, in one write of the applications file.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void saveAppPlugins(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief List the global client commands and those of each application.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getClientCommands(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Save the global client commands and those of some applications.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void saveClientCommands(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief List plugins with their state and options.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPlugins(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Activate or deactivate a plugin and set its options.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void savePluginConfig(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief List the plugin options and plugins each client overrides.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getClientPluginOptions(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Replace the plugin options and plugins a client overrides.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void saveClientPluginOptions(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Unpair a client and remove its plugin overrides.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void unpair(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Unpair every client and remove their plugin overrides.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void unpairAll(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Rename a client, or enable or disable it.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void updateClient(resp_https_t response, req_https_t request);

  /**
   * @brief Start installing a plugin, optionally activating it once the install succeeds.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void installPlugin(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Deactivate a plugin and start uninstalling it.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void uninstallPlugin(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Copy a plugin's folder on this host into the custom plugins directory.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void importPlugin(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Read the update feed of every custom plugin imported from a URL.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void checkPluginUpdates(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Download the latest version of a plugin.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void updatePlugin(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Remove the downloaded update of a bundled plugin, going back to the version that ships with Sunshine.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void useBundledPlugin(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Return the guide to writing plugins, as Markdown.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPluginGuide(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Return the output of the last install or uninstall of a plugin.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPluginLog(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief List the values a plugin's choice option accepts, running the option's choices script.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPluginChoices(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Get a plugin's status, running its status script.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPluginStatus(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Get the notices of every installed, active plugin with a status script, for the home page.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPluginNotices(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Run one of a plugin's actions in the background.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void runPluginAction(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Return a plugin's panel page, which Sunshine's own pages may frame.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void getPluginPanel(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Forward a GET request from a plugin panel to the local port its manifest declares.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void proxyPluginRequest(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Rescan the plugin directories.
   *
   * @param response HTTP response object to populate.
   * @param request HTTP request data from the client.
   */
  void rescanPlugins(const resp_https_t &response, const req_https_t &request);

  /**
   * @brief Add Sunshine's version to a config response.
   *
   * Sets "version" to the numeric version the web UI compares with releases, "display_version"
   * to the version it shows, and "update_check" to whether it may look for newer releases.
   *
   * @param output_tree Response to add the fields to.
   */
  void add_version_info(nlohmann::json &output_tree);

  /**
   * @brief Add the encoder Sunshine is using to a config response.
   *
   * Sets "active_encoder" to the encoder the last probe chose, such as `nvenc`, so the web UI can recommend
   * settings for it. It's empty when no probe has found an encoder. Sets "nvenc_engines" to the NVENC units
   * the GPU reported, or 0 when that isn't known.
   *
   * @param output_tree Response to add the fields to.
   * @param encoder_name Name of the encoder the last probe chose.
   * @param nvenc_engines NVENC units the GPU reported, or 0 when unknown.
   */
  void add_encoder_info(nlohmann::json &output_tree, std::string_view encoder_name, int nvenc_engines);

  /**
   * @brief Add which virtual input drivers are installed to a config response.
   *
   * Sets "virtualhid_driver_installed" and "vigembus_installed", so the home page can tell whether controllers have
   * any driver and whether to recommend the Virtual HID Driver plugin.
   *
   * @param output_tree Response to add the fields to.
   * @param virtualhid_driver_installed Whether the Virtual HID Driver is installed.
   * @param vigembus_installed Whether the ViGEmBus driver is installed.
   */
  void add_virtual_input_info(nlohmann::json &output_tree, bool virtualhid_driver_installed, bool vigembus_installed);

  void closeApp(const resp_https_t &response, const req_https_t &request);

  void restoreDisplays(const resp_https_t &response, const req_https_t &request);

  void resetPortalToken(const resp_https_t &response, const req_https_t &request);

#ifdef SUNSHINE_TESTS
  using portal_token_path_provider_t = std::function<std::filesystem::path()>;  ///< Test provider for the XDG Portal token path.

  /**
   * @brief Replace the XDG Portal token path provider for unit tests.
   *
   * @param path_provider Provider returning the token path used by the reset endpoint.
   */
  void set_portal_token_path_provider_for_testing(portal_token_path_provider_t path_provider);

  /**
   * @brief Restore the production XDG Portal token path provider after a unit test.
   */
  void reset_portal_token_path_provider_for_testing();

  /**
   * @brief Replace what `restart()` does once it has answered, for unit tests.
   *
   * @param restart Called instead of restarting Sunshine, or empty to restart it again.
   */
  void set_restart_for_testing(std::function<void()> restart);
#endif

  // Browse helper functions (also exposed for unit testing)
  /**
   * @brief Checks whether a directory entry qualifies as an executable file.
   * @param entry The directory entry to check.
   * @param status The cached file status for the entry.
   * @return True if the file should be included in an executable-type listing.
   */
  bool is_browsable_executable(const std::filesystem::directory_entry &entry, const std::filesystem::file_status &status);

  /**
   * @brief Lists, filters, and sorts the entries of a directory for the browse API.
   * @param dir_path The directory to list.
   * @param type_str Filter type: "directory", "executable", "file", or "any".
   * @return Sorted JSON array of entry objects with name/type/path fields.
   */
  nlohmann::json build_browse_entries(const std::filesystem::path &dir_path, const std::string &type_str);

#ifdef _WIN32
  /**
   * @brief Builds a JSON array of available Windows drive letters.
   * @return JSON array of drive-letter entries.
   */
  nlohmann::json get_windows_drives();
#endif
}  // namespace confighttp

// mime types map
/**
 * @brief File-extension to MIME-type mapping used when serving the Web UI.
 */
const std::map<std::string, std::string> mime_types = {
  {"css", "text/css"},
  {"gif", "image/gif"},
  {"htm", "text/html"},
  {"html", "text/html"},
  {"ico", "image/x-icon"},
  {"jpeg", "image/jpeg"},
  {"jpg", "image/jpeg"},
  {"js", "application/javascript"},
  {"json", "application/json"},
  {"png", "image/png"},
  {"svg", "image/svg+xml"},
  {"ttf", "font/ttf"},
  {"txt", "text/plain"},
  {"woff2", "font/woff2"},
  {"xml", "text/xml"},
};
