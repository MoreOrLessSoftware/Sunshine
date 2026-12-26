/**
 * @file src/confighttp.cpp
 * @brief Definitions for the Web UI Config HTTP server.
 *
 * @todo Authentication, better handling of routes common to nvhttp, cleanup
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

// standard includes
#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <new>
#include <optional>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// lib includes
#include <boost/algorithm/string.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/filesystem.hpp>
#include <lizardbyte/common/env.h>
#include <nlohmann/json.hpp>
#include <Simple-Web-Server/crypto.hpp>
#include <Simple-Web-Server/server_https.hpp>

#ifdef _WIN32
  #include "platform/windows/misc.h"
  #include "platform/windows/utf_utils.h"

  #include <Windows.h>
#endif

// local includes
#include "client_commands.h"
#include "config.h"
#include "confighttp.h"
#include "crypto.h"
#include "display_device.h"
#include "display_restore.h"
#include "display_version.h"
#include "file_handler.h"
#include "globals.h"
#include "httpcommon.h"
#include "input.h"
#include "logging.h"
#include "network.h"
#include "nvenc/nvenc_engines.h"
#include "nvhttp.h"
#include "platform/common.h"
#include "plugins.h"
#include "process.h"
#include "rtsp.h"
#include "session_trace.h"
#include "system_tray.h"
#include "utility.h"
#include "uuid.h"
#include "video.h"
#include "webui_auth.h"
#include "webui_cert.h"

using namespace std::literals;

namespace confighttp {
  namespace fs = std::filesystem;

  /**
   * @brief HTTPS server type used for Sunshine's configuration UI.
   */
  using https_server_t = SimpleWeb::Server<SimpleWeb::HTTPS>;

  /**
   * @brief Case-insensitive map used for HTTP headers and query parameters.
   */
  using args_t = SimpleWeb::CaseInsensitiveMultimap;
  /**
   * @brief Shared HTTPS response object passed to configuration handlers.
   */
  using resp_https_t = std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response>;
  /**
   * @brief Shared HTTPS request object received by configuration handlers.
   */
  using req_https_t = std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request>;
  /**
   * @brief Handler signature for configuration UI HTTPS routes.
   */
  using https_handler_t = std::function<void(resp_https_t, req_https_t)>;

  namespace {
#if defined(linux) || defined(__FreeBSD__) || defined(SUNSHINE_TESTS)
    using portal_token_path_provider_t = std::function<fs::path()>;  ///< Provider for the XDG Portal token path.
#endif

#if defined(linux) || defined(__FreeBSD__) || defined(SUNSHINE_TESTS)
    /**
     * @brief Return the path provider for the saved XDG Portal restore token.
     *
     * @return Path provider for the current build.
     */
    auto &portal_token_path_provider() {
  #ifdef SUNSHINE_TESTS
      static portal_token_path_provider_t path_provider = []() {
        return platf::appdata() / "portal_token";
      };
  #else
      static const portal_token_path_provider_t path_provider = []() {
        return platf::appdata() / "portal_token";
      };
  #endif
      return path_provider;
    }
#endif

    /**
     * @brief Return what `restart()` runs once it has answered.
     *
     * @return The restart, which unit tests can replace.
     */
    std::function<void()> &restart_function() {
      static std::function<void()> restart = []() {
        platf::restart();
      };
      return restart;
    }
  }  // namespace

  /**
   * @brief Client certificate operations accepted by the configuration API.
   */
  enum class op_e {
    ADD,  ///< Add client
    REMOVE  ///< Remove client
  };

#ifdef SUNSHINE_TESTS
  void set_portal_token_path_provider_for_testing(confighttp::portal_token_path_provider_t path_provider) {
    portal_token_path_provider() = std::move(path_provider);
  }

  void reset_portal_token_path_provider_for_testing() {
    portal_token_path_provider() = []() {
      return platf::appdata() / "portal_token";
    };
  }

  void set_restart_for_testing(std::function<void()> restart) {
    restart_function() = restart ? std::move(restart) : []() {
      platf::restart();
    };
  }
#endif

  // CSRF token management
  /**
   * @brief CSRF token value and its expiration deadline.
   */
  struct csrf_token_t {
    std::string token;  ///< Random token value that must be echoed by the client.
    std::chrono::steady_clock::time_point expiration;  ///< Monotonic deadline after which the token is rejected.
  };

  std::map<std::string, csrf_token_t, std::less<>> csrf_tokens;  ///< CSRF tokens by client identifier. NOSONAR(cpp:S5421) - intentionally mutable global
  std::mutex csrf_tokens_mutex;  ///< Mutex protecting CSRF token storage. NOSONAR(cpp:S5421) - intentionally mutable global

  // CSRF token configuration
  /**
   * @brief Number of random bytes used when generating a CSRF token.
   */
  constexpr auto CSRF_TOKEN_SIZE = 32;  // 32 bytes = 256 bits
  /**
   * @brief Amount of time a generated CSRF token remains valid.
   */
  constexpr auto CSRF_TOKEN_LIFETIME = std::chrono::hours(1);  // Tokens valid for 1 hour

  void add_version_info(nlohmann::json &output_tree) {
    output_tree["version"] = PROJECT_VERSION;
    output_tree["display_version"] = std::string(display_version());
#ifdef SUNSHINE_DISABLE_UPDATE_CHECK
    output_tree["update_check"] = false;
#else
    output_tree["update_check"] = true;
#endif
  }

  void add_encoder_info(nlohmann::json &output_tree, std::string_view encoder_name, int nvenc_engines) {
    output_tree["active_encoder"] = std::string {encoder_name};
    output_tree["nvenc_engines"] = nvenc_engines;
  }

  void add_virtual_input_info(nlohmann::json &output_tree, bool virtualhid_driver_installed, bool vigembus_installed) {
    output_tree["virtualhid_driver_installed"] = virtualhid_driver_installed;
    output_tree["vigembus_installed"] = vigembus_installed;
  }

  /**
   * @brief Log the request details.
   * @param request The HTTP request object.
   */
  void print_req(const req_https_t &request) {
    BOOST_LOG(debug) << "METHOD :: "sv << request->method;
    BOOST_LOG(debug) << "DESTINATION :: "sv << request->path;

    for (auto &[name, val] : request->header) {
      const bool secret = boost::iequals(name, "Authorization") || boost::iequals(name, "Cookie");
      BOOST_LOG(debug) << name << " -- " << (secret ? "CREDENTIALS REDACTED" : val);
    }

    BOOST_LOG(debug) << " [--] "sv;

    for (auto &[name, val] : request->parse_query_string()) {
      BOOST_LOG(debug) << name << " -- " << val;
    }

    BOOST_LOG(debug) << " [--] "sv;
  }

  /**
   * @brief Send a response.
   * @param response The HTTP response object.
   * @param output_tree The JSON tree to send.
   */
  void send_response(const resp_https_t &response, const nlohmann::json &output_tree) {
    send_response(response, output_tree, {});
  }

  /**
   * @brief Send a JSON response with extra headers.
   * @param response The HTTP response object.
   * @param output_tree The JSON tree to send.
   * @param extra_headers Headers to add, such as `Set-Cookie`.
   */
  void send_response(const resp_https_t &response, const nlohmann::json &output_tree, const SimpleWeb::CaseInsensitiveMultimap &extra_headers) {
    SimpleWeb::CaseInsensitiveMultimap headers = extra_headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(output_tree.dump(), headers);
  }

  /**
   * @brief Send a 401 Unauthorized response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void send_unauthorized(const resp_https_t &response, const req_https_t &request) {
    auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    BOOST_LOG(info) << "Web UI: ["sv << address << "] -- not authorized"sv;

    constexpr auto code = SimpleWeb::StatusCode::client_error_unauthorized;

    nlohmann::json tree;
    tree["status_code"] = code;
    tree["status"] = false;
    tree["error"] = "Unauthorized";

    // No WWW-Authenticate challenge: it would make browsers show their own login prompt
    const SimpleWeb::CaseInsensitiveMultimap headers {
      {"Content-Type", "application/json"},
      {"X-Frame-Options", "DENY"},
      {"Content-Security-Policy", "frame-ancestors 'none';"}
    };

    response->write(code, tree.dump(), headers);
  }

  /**
   * @brief Send a redirect response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param path The path to redirect to.
   */
  void send_redirect(const resp_https_t &response, const req_https_t &request, const char *path) {
    auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    BOOST_LOG(info) << "Web UI: ["sv << address << "] -- not authorized"sv;
    const SimpleWeb::CaseInsensitiveMultimap headers {
      {"Location", path},
      {"X-Frame-Options", "DENY"},
      {"Content-Security-Policy", "frame-ancestors 'none';"}
    };
    response->write(SimpleWeb::StatusCode::redirection_temporary_redirect, headers);
  }

  std::string session_cookie_name() {
    return std::format("sunshine_session_{}", net::map_port(PORT_HTTPS));
  }

  std::optional<std::string> request_session_token(const req_https_t &request) {
    const auto cookie = request->header.find("Cookie");
    if (cookie == request->header.end()) {
      return std::nullopt;
    }
    return webui_auth::find_cookie(cookie->second, session_cookie_name());
  }

  std::optional<std::string> request_session_id(const req_https_t &request) {
    if (config::sunshine.username.empty()) {
      return std::nullopt;
    }
    const auto token = request_session_token(request);
    return token ? webui_auth::sessions().validate(*token) : std::nullopt;
  }

  bool is_navigation(const req_https_t &request) {
    if (const auto mode = request->header.find("Sec-Fetch-Mode"); mode != request->header.end()) {
      return boost::iequals(mode->second, "navigate");
    }
    const auto accept = request->header.find("Accept");
    return accept != request->header.end() && accept->second.find("text/html") != std::string::npos;
  }

  std::optional<std::pair<std::string, std::string>> parse_basic_auth(std::string_view header) {
    constexpr auto scheme = "Basic "sv;
    if (header.size() <= scheme.size() || !boost::iequals(header.substr(0, scheme.size()), scheme)) {
      return std::nullopt;
    }

    const auto decoded = SimpleWeb::Crypto::Base64::decode(std::string {header.substr(scheme.size())});
    const auto colon = decoded.find(':');
    if (colon == std::string::npos || colon + 1 >= decoded.size()) {
      return std::nullopt;
    }
    return std::make_pair(decoded.substr(0, colon), decoded.substr(colon + 1));
  }

  void send_login_redirect(const resp_https_t &response, const req_https_t &request) {
    std::string target = request->path;
    if (!request->query_string.empty()) {
      target += '?' + request->query_string;
    }
    const auto location = "/login?next=" + http::url_escape(target);
    send_redirect(response, request, location.c_str());
  }

  void send_too_many_requests(const resp_https_t &response, const req_https_t &request, std::chrono::seconds retry_after) {
    auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    BOOST_LOG(warning) << "Web UI: ["sv << address << "] -- too many failed logins, must wait "sv << retry_after.count() << 's';

    constexpr auto code = SimpleWeb::StatusCode::client_error_too_many_requests;
    nlohmann::json tree;
    tree["status_code"] = code;
    tree["status"] = false;
    tree["error"] = "Too many failed logins";
    tree["retry_after"] = retry_after.count();

    const SimpleWeb::CaseInsensitiveMultimap headers {
      {"Content-Type", "application/json"},
      {"Retry-After", std::to_string(retry_after.count())},
      {"X-Frame-Options", "DENY"},
      {"Content-Security-Policy", "frame-ancestors 'none';"}
    };
    response->write(code, tree.dump(), headers);
  }

  /**
   * @brief Authenticate the user.
   *
   * A valid session cookie is accepted on every route. HTTP Basic credentials are accepted on requests that are not
   * page loads, when `webui_basic_auth` is on, for scripts. A page load without a session is sent to the login page;
   * anything else gets 401 Unauthorized.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @return True if the user is authenticated, false otherwise.
   */
  bool authenticate(const resp_https_t &response, const req_https_t &request) {
    auto address = net::addr_to_normalized_string(request->remote_endpoint().address());

    if (const auto ip_type = net::from_address(address); ip_type > http::origin_web_ui_allowed) {
      BOOST_LOG(info) << "Web UI: ["sv << address << "] -- denied"sv;
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return false;
    }

    // If credentials are shown, redirect the user to a /welcome page
    if (config::sunshine.username.empty()) {
      send_redirect(response, request, "/welcome");
      return false;
    }

    if (request_session_id(request)) {
      return true;
    }

    const bool navigation = is_navigation(request);
    if (const auto auth = request->header.find("authorization"); auth != request->header.end() && !navigation && config::sunshine.webui_basic_auth) {
      if (const auto wait = webui_auth::login_limiter().retry_after(address); wait > std::chrono::seconds::zero()) {
        send_too_many_requests(response, request, wait);
        return false;
      }

      if (const auto credentials = parse_basic_auth(auth->second); credentials && webui_auth::check_credentials(credentials->first, credentials->second)) {
        webui_auth::login_limiter().success(address);
        return true;
      }

      webui_auth::login_limiter().failure(address);
      BOOST_LOG(warning) << "Web UI: ["sv << address << "] -- Basic authentication failed"sv;
    }

    if (navigation && request->method == "GET") {
      send_login_redirect(response, request);
      return false;
    }

    send_unauthorized(response, request);
    return false;
  }

  /**
   * @brief Send a 404 Not Found response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param error_message The error message to include in the response.
   */
  void not_found(const resp_https_t &response, [[maybe_unused]] const req_https_t &request, const std::string &error_message) {
    constexpr auto code = SimpleWeb::StatusCode::client_error_not_found;

    nlohmann::json tree;
    tree["status_code"] = code;
    tree["error"] = error_message;

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");

    response->write(code, tree.dump(), headers);
  }

  /**
   * @brief Send a 400 Bad Request response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param error_message The error message to include in the response.
   */
  void bad_request(const resp_https_t &response, [[maybe_unused]] const req_https_t &request, const std::string &error_message) {
    constexpr auto code = SimpleWeb::StatusCode::client_error_bad_request;

    nlohmann::json tree;
    tree["status_code"] = code;
    tree["status"] = false;
    tree["error"] = error_message;

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");

    response->write(code, tree.dump(), headers);
  }

  /**
   * @brief Validate the request content type and send a bad request when mismatched.
   */
  bool check_content_type(const resp_https_t &response, const req_https_t &request, const std::string_view &contentType) {
    const auto requestContentType = request->header.find("content-type");
    if (requestContentType == request->header.end()) {
      bad_request(response, request, "Content type not provided");
      return false;
    }
    // Extract the media type part before any parameters (e.g., charset)
    std::string actualContentType = requestContentType->second;
    if (const size_t semicolonPos = actualContentType.find(';'); semicolonPos != std::string::npos) {
      actualContentType = actualContentType.substr(0, semicolonPos);
    }

    // Trim whitespace and convert to lowercase for case-insensitive comparison
    boost::algorithm::trim(actualContentType);
    boost::algorithm::to_lower(actualContentType);

    std::string expectedContentType(contentType);
    boost::algorithm::to_lower(expectedContentType);

    if (actualContentType != expectedContentType) {
      bad_request(response, request, "Content type mismatch");
      return false;
    }
    return true;
  }

  /**
   * @brief Get a unique client identifier for CSRF token management.
   * @param request The HTTP request object.
   * @return A unique identifier based on the login session, username or IP address.
   */
  std::string get_client_id(const req_https_t &request) {
    // A logged-in browser is identified by its session
    if (const auto session_id = request_session_id(request)) {
      return "session:" + *session_id;
    }

    // Try to use the authenticated username as client ID
    if (const auto auth = request->header.find("authorization"); !config::sunshine.username.empty() && auth != request->header.end()) {
      if (const auto credentials = parse_basic_auth(auth->second)) {
        return credentials->first;  // Return username
      }
    }

    // Fall back to IP address if no username
    return net::addr_to_normalized_string(request->remote_endpoint().address());
  }

  /**
   * @brief Generate a new CSRF token for a client.
   * @param client_id A unique identifier for the client (e.g., session ID or username).
   * @return The generated CSRF token.
   */
  std::string generate_csrf_token(const std::string &client_id) {
    // Generate a cryptographically secure random token
    std::string token = crypto::rand_alphabet(CSRF_TOKEN_SIZE);

    std::scoped_lock lock(csrf_tokens_mutex);

    // Clean up expired tokens first
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(csrf_tokens, [&now](const auto &entry) {
      return entry.second.expiration < now;
    });

    // Store the token with expiration
    csrf_tokens[client_id] = csrf_token_t {
      token,
      now + CSRF_TOKEN_LIFETIME
    };

    return token;
  }

  /**
   * @brief Validate a stored CSRF token for a client against a provided token string.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param client_id A unique identifier for the client.
   * @param provided_token The token string to validate.
   * @return True if the token is valid, false otherwise.
   */
  bool validate_stored_csrf_token(const resp_https_t &response, const req_https_t &request, const std::string_view client_id, const std::string_view provided_token) {
    std::scoped_lock lock(csrf_tokens_mutex);
    const auto token_it = csrf_tokens.find(client_id);

    if (token_it == csrf_tokens.end()) {
      auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
      BOOST_LOG(error) << "Web UI: ["sv << address << "] -- CSRF token validation failed: no token found for client"sv;
      bad_request(response, request, "Invalid CSRF token");
      return false;
    }

    if (const auto now = std::chrono::steady_clock::now(); token_it->second.expiration < now) {
      csrf_tokens.erase(token_it);
      auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
      BOOST_LOG(error) << "Web UI: ["sv << address << "] -- CSRF token validation failed: token expired"sv;
      bad_request(response, request, "CSRF token expired");
      return false;
    }

    if (token_it->second.token != provided_token) {
      auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
      BOOST_LOG(error) << "Web UI: ["sv << address << "] -- CSRF token validation failed: token mismatch"sv;
      bad_request(response, request, "Invalid CSRF token");
      return false;
    }

    return true;
  }

  /**
   * @brief Validate CSRF token.
   */
  bool validate_csrf_token(const resp_https_t &response, const req_https_t &request, const std::string &client_id) {
    // Helper function to check if a URL starts with any allowed origin
    auto is_allowed_origin = [](const std::string_view url) {
      return std::ranges::any_of(config::sunshine.csrf_allowed_origins, [&url](const std::string &allowed_origin) {
        // Ensure exact prefix match (with ":" or "/" after to prevent malicious.com matching allowed.com)
        if (url.rfind(allowed_origin, 0) != 0) {  // rfind with pos=0 checks if the url starts with allowed_origin
          return false;
        }
        // Check that it's followed by ":" (port) or "/" (path) or is an exact match
        const size_t len = allowed_origin.length();
        return url.length() == len || url[len] == ':' || url[len] == '/';
      });
    };

    // The web UI itself: the page's origin is the address the request was sent to. Another site cannot fake this,
    // since browsers set both headers.
    const auto host_it = request->header.find("Host");
    const auto own_origin = host_it == request->header.end() ? ""s : "https://" + host_it->second;
    const auto is_own_origin = [&own_origin](const std::string_view url) {
      return own_origin.size() > "https://"sv.size() && boost::istarts_with(url, own_origin) && (url.size() == own_origin.size() || url[own_origin.size()] == '/');
    };

    // Otherwise, check the Origin or Referer header against the configured allowed origins
    const auto origin_it = request->header.find("Origin");
    if (origin_it != request->header.end() ? is_own_origin(origin_it->second) : request->header.contains("Referer") && is_own_origin(request->header.find("Referer")->second)) {
      return true;
    }
    if (origin_it != request->header.end() && is_allowed_origin(origin_it->second)) {
      // Same origin request - allow without CSRF token
      return true;
    }

    // If we have a Referer header, check if it's same-origin
    const auto referer_it = request->header.find("Referer");
    if (referer_it != request->header.end() && is_allowed_origin(referer_it->second)) {
      // Same origin request - allow without CSRF token
      return true;
    }

    // If neither Origin nor Referer is present, this cannot be a browser-initiated CSRF attack.
    // Non-browser clients (e.g. curl, scripts) never send these headers, and a malicious web page
    // cannot cause a non-browser client to make requests on a user's behalf.
    if (origin_it == request->header.end() && referer_it == request->header.end()) {
      return true;
    }

    // A browser-like request arrived with an Origin/Referer that doesn't match an allowed origin.
    // Require a CSRF token.
    const std::string_view blocked_origin = (origin_it != request->header.end()) ? origin_it->second : referer_it->second;
    // Extract token from X-CSRF-Token header
    const auto header_it = request->header.find("X-CSRF-Token");
    if (header_it == request->header.end()) {
      // Also check query parameters as fallback
      auto query_params = request->parse_query_string();
      const auto query_it = query_params.find("csrf_token");
      if (query_it == query_params.end()) {
        auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
        BOOST_LOG(error) << "Web UI: ["sv << address << "] -- CSRF protection blocked request from origin: "sv << blocked_origin;
        BOOST_LOG(error) << "Web UI: To allow this origin, add it to the 'csrf_allowed_origins' option in your Sunshine configuration"sv;
        bad_request(response, request, "Missing CSRF token");
        return false;
      }

      return validate_stored_csrf_token(response, request, client_id, query_it->second);
    }

    // Validate token from header
    return validate_stored_csrf_token(response, request, client_id, header_it->second);
  }

  /**
   * @brief Validates the application index and sends an error response if invalid.
   */
  bool check_app_index(const resp_https_t &response, const req_https_t &request, int index) {
    std::string file = file_handler::read_file(config::stream.file_apps.c_str());
    nlohmann::json file_tree = nlohmann::json::parse(file);
    if (const auto &apps = file_tree["apps"]; index < 0 || index >= static_cast<int>(apps.size())) {
      std::string error;
      if (const int max_index = static_cast<int>(apps.size()) - 1; max_index < 0) {
        error = "No applications found";
      } else {
        error = std::format("'index' {} out of range, max index is {}", index, max_index);
      }
      bad_request(response, request, error);
      return false;
    }
    return true;
  }

  /**
   * @brief Get an HTML page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param html_file The HTML file to serve (relative to WEB_DIR).
   * @param require_auth Whether to require authentication (default: true).
   * @param redirect_if_username If true, redirect to "/" when the username is set (for welcome page).
   */
  void getPage(const resp_https_t &response, const req_https_t &request, const char *html_file, const bool require_auth, const bool redirect_if_username) {
    // Special handling for welcome page: redirect if the username is already set
    if (redirect_if_username && !config::sunshine.username.empty()) {
      send_redirect(response, request, "/");
      return;
    }

    if (require_auth && !authenticate(response, request)) {
      return;
    }

    print_req(request);

    const std::string content = file_handler::read_file((std::string(WEB_DIR) + html_file).c_str());
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");

    // prevent click jacking
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");

    response->write(content, headers);
  }

  /**
   * @brief Get the favicon image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @todo combine function with getSunshineLogoImage and possibly getNodeModules
   * @todo use mime_types map
   */
  void getFaviconImage(const resp_https_t &response, const req_https_t &request) {
    print_req(request);

    std::ifstream in(WEB_DIR "images/sunshine.ico", std::ios::binary);
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "image/x-icon");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, in, headers);
  }

  /**
   * @brief Get the Sunshine logo image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @todo combine function with getFaviconImage and possibly getNodeModules
   * @todo use mime_types map
   */
  void getSunshineLogoImage(const resp_https_t &response, const req_https_t &request) {
    print_req(request);

    std::ifstream in(WEB_DIR "images/logo-sunshine-45.png", std::ios::binary);
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "image/png");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, in, headers);
  }

  /**
   * @brief Check if a path is a child of another path.
   * @param base The base path.
   * @param query The path to check.
   * @return True if the path is a child of the base path, false otherwise.
   */
  bool isChildPath(fs::path const &base, fs::path const &query) {
    auto relPath = fs::relative(base, query);
    return *(relPath.begin()) != fs::path("..");
  }

  /**
   * @brief Get an asset.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getAsset(const resp_https_t &response, const req_https_t &request) {
    print_req(request);
    fs::path webDirPath(WEB_DIR);
    fs::path nodeModulesPath(webDirPath / "assets");

    // .relative_path is needed to shed any leading slash that might exist in the request path
    auto filePath = fs::weakly_canonical(webDirPath / fs::path(request->path).relative_path());

    // Don't do anything if the file does not exist or is outside the assets directory
    if (!isChildPath(filePath, nodeModulesPath)) {
      BOOST_LOG(warning) << "Someone requested a path " << filePath << " that is outside the assets folder";
      bad_request(response, request);
      return;
    }
    if (!fs::exists(filePath)) {
      not_found(response, request);
      return;
    }

    auto relPath = fs::relative(filePath, webDirPath);
    // get the mime type from the file extension mime_types map
    // remove the leading period from the extension
    auto mimeType = mime_types.find(relPath.extension().string().substr(1));
    // check if the extension is in the map at the x position
    if (mimeType == mime_types.end()) {
      bad_request(response, request);
      return;
    }

    // if it is, set the content type to the mime type
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", mimeType->second);
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    std::ifstream in(filePath.string(), std::ios::binary);
    response->write(SimpleWeb::StatusCode::success_ok, in, headers);
  }

  /**
   * @brief Get a CSRF token for the authenticated user.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/csrf-token| GET| null}
   */
  void getCSRFToken(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::string client_id = get_client_id(request);
    std::string token = generate_csrf_token(client_id);

    nlohmann::json output_tree;
    output_tree["csrf_token"] = token;
    send_response(response, output_tree);
  }

  /**
   * @brief Get the list of available applications.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps| GET| null}
   */
  void getApps(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      std::string content = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json file_tree = nlohmann::json::parse(content);

      // Legacy versions of Sunshine used strings for boolean and integers, let's convert them
      // List of keys to convert to boolean
      const std::vector<std::string> boolean_keys = {
        "exclude-global-prep-cmd",
        "elevated",
        "auto-detach",
        "wait-all"
      };

      // List of keys to convert to integers
      std::vector<std::string> integer_keys = {
        "exit-timeout"
      };

      // Walk fileTree and convert true/false strings to boolean or integer values
      for (auto &app : file_tree["apps"]) {
        for (const auto &key : boolean_keys) {
          if (app.contains(key) && app[key].is_string()) {
            app[key] = app[key] == "true";
          }
        }
        for (const auto &key : integer_keys) {
          if (app.contains(key) && app[key].is_string()) {
            app[key] = std::stoi(app[key].get<std::string>());
          }
        }
        if (app.contains("prep-cmd")) {
          for (auto &prep : app["prep-cmd"]) {
            if (prep.contains("elevated") && prep["elevated"].is_string()) {
              prep["elevated"] = prep["elevated"] == "true";
            }
          }
        }
      }

      send_response(response, file_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "GetApps: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Save an application. To save a new application, the index must be `-1`. To update an existing application, you must provide the current index of the application.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "name": "Application Name",
   *   "output": "Log Output Path",
   *   "cmd": "Command to run the application",
   *   "index": -1,
   *   "exclude-global-prep-cmd": false,
   *   "exclude-plugins": [
   *     "plugin-id"
   *   ],
   *   "plugin-options": {
   *     "plugin-id": {
   *       "option-id": "value"
   *     }
   *   },
   *   "elevated": false,
   *   "auto-detach": true,
   *   "wait-all": true,
   *   "exit-timeout": 5,
   *   "prep-cmd": [
   *     {
   *       "do": "Command to prepare",
   *       "undo": "Command to undo preparation",
   *       "elevated": false,
   *       "type": "app or connect"
   *     }
   *   ],
   *   "detached": [
   *     "Detached command"
   *   ],
   *   "image-path": "Full path to the application image. Must be a png file."
   * }
   * @endcode
   *
   * @api_examples{/api/apps| POST| {"name":"Hello, World!","index":-1}}
   */
  void saveApp(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      // TODO: Input Validation
      nlohmann::json output_tree;
      nlohmann::json input_tree = nlohmann::json::parse(ss);
      std::string file = file_handler::read_file(config::stream.file_apps.c_str());
      BOOST_LOG(info) << file;
      nlohmann::json file_tree = nlohmann::json::parse(file);

      if (input_tree["prep-cmd"].empty()) {
        input_tree.erase("prep-cmd");
      }

      if (input_tree["detached"].empty()) {
        input_tree.erase("detached");
      }

      if (input_tree.contains("exclude-plugins") && input_tree["exclude-plugins"].empty()) {
        input_tree.erase("exclude-plugins");
      }

      if (input_tree.contains("plugin-options")) {
        std::string error;
        auto plugin_options = plugins::normalize_app_overrides(input_tree["plugin-options"], error);
        if (!plugin_options) {
          bad_request(response, request, error);
          return;
        }
        if (plugin_options->empty()) {
          input_tree.erase("plugin-options");
        } else {
          input_tree["plugin-options"] = std::move(*plugin_options);
        }
      }

      auto &apps_node = file_tree["apps"];
      int index = input_tree["index"].get<int>();  // this will intentionally cause an exception if the provided value is the wrong type

      input_tree.erase("index");

      if (index == -1) {
        apps_node.push_back(input_tree);
      } else {
        nlohmann::json newApps = nlohmann::json::array();
        for (size_t i = 0; i < apps_node.size(); ++i) {
          if (i == index) {
            newApps.push_back(input_tree);
          } else {
            newApps.push_back(apps_node[i]);
          }
        }
        file_tree["apps"] = newApps;
      }

      // Sort the apps array by name
      std::sort(apps_node.begin(), apps_node.end(), [](const nlohmann::json &a, const nlohmann::json &b) {
        return a["name"].get<std::string>() < b["name"].get<std::string>();
      });

      file_handler::write_file(config::stream.file_apps.c_str(), file_tree.dump(4));
      proc::refresh(config::stream.file_apps);

      output_tree["status"] = true;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveApp: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Set which plugins several applications opt out of, and the plugin options they override, in one write of
   * the applications file.
   * Each entry names an application by its current index and name; the request fails without changing
   * anything when an index is out of range or the name no longer matches, such as after another edit.
   * Applications that are not listed are left as they are. A missing `exclude-plugins` clears the exclusions,
   * while a missing `plugin-options` keeps the overrides.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "apps": [
   *     {
   *       "index": 0,
   *       "name": "Desktop",
   *       "exclude-plugins": [
   *         "plugin-id"
   *       ],
   *       "plugin-options": {
   *         "other-plugin-id": {
   *           "option-id": "value"
   *         }
   *       }
   *     }
   *   ]
   * }
   * @endcode
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/plugins| POST| {"apps":[{"index":0,"name":"Desktop","exclude-plugins":["rtss-limit"]}]}}
   */
  void saveAppPlugins(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      const nlohmann::json input_tree = nlohmann::json::parse(ss);
      if (!input_tree.is_object() || !input_tree.contains("apps") || !input_tree["apps"].is_array()) {
        bad_request(response, request, "'apps' must be an array");
        return;
      }

      nlohmann::json file_tree = nlohmann::json::parse(file_handler::read_file(config::stream.file_apps.c_str()));
      auto &apps_node = file_tree["apps"];

      // Each entry is checked before any is applied, so a bad one changes nothing
      std::vector<std::optional<nlohmann::json>> plugin_options;
      for (const auto &entry : input_tree["apps"]) {
        if (!entry.is_object() || !entry.contains("index") || !entry["index"].is_number_integer() || !entry.contains("name") || !entry["name"].is_string()) {
          bad_request(response, request, "each app needs an integer 'index' and a string 'name'");
          return;
        }
        const auto index = entry["index"].get<std::int64_t>();
        if (index < 0 || std::cmp_greater_equal(index, apps_node.size()) || apps_node[index].value("name", "") != entry["name"].get<std::string>()) {
          bad_request(response, request, "the applications have changed; reload and try again");
          return;
        }

        const auto exclusions = entry.value("exclude-plugins", nlohmann::json::array());
        if (!exclusions.is_array() || !std::ranges::all_of(exclusions, [](const nlohmann::json &id) {
              return id.is_string();
            })) {
          bad_request(response, request, "'exclude-plugins' must be an array of strings");
          return;
        }

        auto &options = plugin_options.emplace_back();
        if (entry.contains("plugin-options")) {
          std::string error;
          options = plugins::normalize_app_overrides(entry["plugin-options"], error);
          if (!options) {
            bad_request(response, request, error);
            return;
          }
        }
      }

      for (std::size_t i = 0; i < input_tree["apps"].size(); ++i) {
        const auto &entry = input_tree["apps"][i];
        auto &app = apps_node[entry["index"].get<std::size_t>()];
        if (const auto exclusions = entry.value("exclude-plugins", nlohmann::json::array()); exclusions.empty()) {
          app.erase("exclude-plugins");
        } else {
          app["exclude-plugins"] = exclusions;
        }
        if (!plugin_options[i]) {
          continue;
        }
        if (plugin_options[i]->empty()) {
          app.erase("plugin-options");
        } else {
          app["plugin-options"] = std::move(*plugin_options[i]);
        }
      }

      file_handler::write_file(config::stream.file_apps.c_str(), file_tree.dump(4));
      proc::refresh(config::stream.file_apps);

      nlohmann::json output_tree;
      output_tree["status"] = true;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveAppPlugins: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief List the client commands: the global ones and those of each application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The response is JSON in the following format, with applications in the order of the applications file:
   * @code{.json}
   * {
   *   "status": true,
   *   "commands": [{"id": "...", "label": "Task Manager", "icon": "material:monitoring", "close-menu": true,
   *                 "type": "keys", "steps": [[162, 160, 27]]}],
   *   "program-groups": [{"id": "...", "label": "Photoshop", "icon": "", "programs": ["photoshop.exe"], "commands": []}],
   *   "plugin-commands": {"nyrna/toggle": {"label": "Pause Game", "icon": "material:pause"}},
   *   "apps": [{"index": 0, "name": "Desktop", "client-commands": []}]
   * }
   * @endcode
   *
   * @api_examples{/api/client-commands| GET| null}
   */
  void getClientCommands(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      nlohmann::json apps = nlohmann::json::array();
      const nlohmann::json file_tree = nlohmann::json::parse(file_handler::read_file(config::stream.file_apps.c_str()));
      const auto apps_node = file_tree.value("apps", nlohmann::json::array());
      for (std::size_t i = 0; i < apps_node.size(); i++) {
        const auto &app = apps_node[i];
        apps.push_back({
          {"index", i},
          {"name", app.value("name", "")},
          {"client-commands", client_commands::to_json(client_commands::parse_commands(app.value("client-commands", nlohmann::json()), std::format("app{}", i)))},
        });
      }

      nlohmann::json output_tree;
      output_tree["status"] = true;
      output_tree["commands"] = client_commands::to_json(client_commands::load_global(client_commands::file()));
      output_tree["program-groups"] = client_commands::to_json(client_commands::load_program_groups(client_commands::file()));
      output_tree["plugin-commands"] = client_commands::to_json(client_commands::load_plugin_overrides(client_commands::file()));
      output_tree["apps"] = std::move(apps);
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "GetClientCommands: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Save the client commands: the global ones and those of some applications.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * Every list is checked before anything is written; a list with an invalid command is rejected with the
   * command's label. Applications are named by their current index and name, as for `/api/apps/plugins`.
   * `commands`, `program-groups` and `plugin-commands` may each be left out to keep what's saved, and applications
   * that are not listed keep theirs.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "commands": [{"id": "...", "label": "Escape", "type": "keys", "steps": [[27]]}],
   *   "apps": [{"index": 0, "name": "Desktop", "client-commands": []}]
   * }
   * @endcode
   *
   * @api_examples{/api/client-commands| POST| {"commands":[],"apps":[]}}
   */
  void saveClientCommands(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      const nlohmann::json input_tree = nlohmann::json::parse(ss);
      if (!input_tree.is_object()) {
        bad_request(response, request, "the request must be an object");
        return;
      }

      std::string error;
      std::optional<std::vector<client_commands::command_t>> global;
      if (input_tree.contains("commands")) {
        global = client_commands::parse_commands_strict(input_tree["commands"], error);
        if (!global) {
          bad_request(response, request, error);
          return;
        }
      }

      std::optional<std::vector<client_commands::program_group_t>> program_groups;
      if (input_tree.contains("program-groups")) {
        program_groups = client_commands::parse_program_groups_strict(input_tree["program-groups"], error);
        if (!program_groups) {
          bad_request(response, request, error);
          return;
        }
      }

      std::optional<client_commands::plugin_overrides_t> plugin_overrides;
      if (input_tree.contains("plugin-commands")) {
        plugin_overrides = client_commands::parse_plugin_overrides_strict(input_tree["plugin-commands"], error);
        if (!plugin_overrides) {
          bad_request(response, request, error);
          return;
        }
      }

      const auto app_entries = input_tree.value("apps", nlohmann::json::array());
      if (!app_entries.is_array()) {
        bad_request(response, request, "'apps' must be an array");
        return;
      }

      nlohmann::json file_tree;
      if (!app_entries.empty()) {
        file_tree = nlohmann::json::parse(file_handler::read_file(config::stream.file_apps.c_str()));
        auto &apps_node = file_tree["apps"];

        for (const auto &entry : app_entries) {
          if (!entry.is_object() || !entry.contains("index") || !entry["index"].is_number_integer() || !entry.contains("name") || !entry["name"].is_string()) {
            bad_request(response, request, "each app needs an integer 'index' and a string 'name'");
            return;
          }
          const auto index = entry["index"].get<std::int64_t>();
          if (index < 0 || std::cmp_greater_equal(index, apps_node.size()) || apps_node[index].value("name", "") != entry["name"].get<std::string>()) {
            bad_request(response, request, "the applications have changed; reload and try again");
            return;
          }

          auto commands = client_commands::parse_commands_strict(entry.value("client-commands", nlohmann::json::array()), error);
          if (!commands) {
            bad_request(response, request, std::format("{}: {}", entry["name"].get<std::string>(), error));
            return;
          }

          auto &app = apps_node[index];
          if (commands->empty()) {
            app.erase("client-commands");
          } else {
            app["client-commands"] = client_commands::to_json(*commands);
          }
        }
      }

      if ((global || program_groups || plugin_overrides) && !client_commands::save(client_commands::file(), global, program_groups, error, plugin_overrides)) {
        bad_request(response, request, error);
        return;
      }

      if (!app_entries.empty()) {
        file_handler::write_file(config::stream.file_apps.c_str(), file_tree.dump(4));
        proc::refresh(config::stream.file_apps);
      }

      nlohmann::json output_tree;
      output_tree["status"] = true;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveClientCommands: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief End the current session: disconnect its clients, close the running application and restore the display.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The session ends in the background. The response's `ending` is `false` when there was no session to end.
   *
   * @api_examples{/api/apps/close| POST| null}
   */
  void closeApp(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    const bool ending = nvhttp::end_session();
    BOOST_LOG(info) << (ending ? "Ending the current session from the web UI"sv : "No session to end from the web UI"sv);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["ending"] = ending;
    send_response(response, output_tree);
  }

  /**
   * @brief Delete an application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/9999| DELETE| null}
   */
  void deleteApp(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    try {
      nlohmann::json output_tree;
      nlohmann::json new_apps = nlohmann::json::array();
      const int index = std::stoi(request->path_match[1]);

      if (!check_app_index(response, request, index)) {
        return;
      }

      std::string file = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json file_tree = nlohmann::json::parse(file);
      auto &apps = file_tree["apps"];

      for (size_t i = 0; i < apps.size(); ++i) {
        if (i != index) {
          new_apps.push_back(apps[i]);
        }
      }
      file_tree["apps"] = new_apps;

      file_handler::write_file(config::stream.file_apps.c_str(), file_tree.dump(4));
      proc::refresh(config::stream.file_apps);

      output_tree["status"] = true;
      output_tree["result"] = std::format("application {} deleted", index);
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "DeleteApp: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Get the list of paired clients.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * Each client in `named_certs` has its `name`, `uuid` and `enabled` state, and `last_connected`: when it last
   * started or resumed a stream, in seconds since the Unix epoch, or 0 if it never has.
   *
   * @api_examples{/api/clients/list| GET| null}
   */
  void getClients(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    const nlohmann::json named_certs = nvhttp::get_all_clients();

    nlohmann::json output_tree;
    output_tree["named_certs"] = named_certs;
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Rename a client, or enable or disable it.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the POST request should be JSON serialized in the following format, where `name` and `enabled`
   * are each optional. A name has its surrounding spaces removed and must not be empty then.
   * @code{.json}
   * {
   *   "uuid": "<uuid>",
   *   "name": "Living Room TV",
   *   "enabled": true
   * }
   * @endcode
   *
   * The response's `status` is `false` when no paired client has the UUID.
   *
   * @api_examples{/api/clients/update| POST| {"uuid":"<uuid>","name":"Living Room TV","enabled":true}}
   */
  void updateClient(resp_https_t response, req_https_t request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }
    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      nlohmann::json output_tree;
      std::string uuid = input_tree.value("uuid", "");

      std::optional<std::string> name;
      if (input_tree.contains("name")) {
        if (!input_tree["name"].is_string()) {
          bad_request(response, request, "'name' must be a string");
          return;
        }
        name = boost::algorithm::trim_copy(input_tree["name"].get<std::string>());
        if (name->empty()) {
          bad_request(response, request, "'name' must not be empty");
          return;
        }
      }
      std::optional<bool> enabled;
      if (input_tree.contains("enabled")) {
        if (!input_tree["enabled"].is_boolean()) {
          bad_request(response, request, "'enabled' must be a boolean");
          return;
        }
        enabled = input_tree["enabled"].get<bool>();
      }

      bool found = !nvhttp::get_cert_by_uuid(uuid).empty();
      if (found && name) {
        found = nvhttp::set_client_name(uuid, *name);
      }
      if (found && enabled) {
        found = nvhttp::set_client_enabled(uuid, *enabled);
      }
      output_tree["status"] = found;

      if (found && enabled == false) {
        auto cert = nvhttp::get_cert_by_uuid(uuid);
        if (!cert.empty()) {
          rtsp_stream::terminate_sessions_by_cert(cert);
        }

        if (rtsp_stream::session_count() == 0 && proc::proc.running() > 0) {
          proc::proc.terminate();
        }
      }

      send_response(response, output_tree);
    } catch (nlohmann::json::exception &e) {
      BOOST_LOG(warning) << "Update Client: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Unpair a client.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *  "uuid": "<uuid>"
   * }
   * @endcode
   *
   * @api_examples{/api/unpair| POST| {"uuid":"1234"}}
   */
  void unpair(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();

    try {
      // TODO: Input Validation
      nlohmann::json output_tree;
      const nlohmann::json input_tree = nlohmann::json::parse(ss);
      const std::string uuid = input_tree.value("uuid", "");
      const bool removed = nvhttp::unpair_client(uuid);
      output_tree["status"] = removed;
      if (removed) {
        plugins::forget_client(uuid);
      }

      if (removed && nvhttp::get_all_clients().empty()) {
        proc::proc.terminate();
      }

      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "Unpair: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Unpair all clients.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/clients/unpair-all| POST| null}
   */
  void unpairAll(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nvhttp::erase_all_clients();
    plugins::forget_client({});
    proc::proc.terminate();

    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Get the configuration settings.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/config| GET| null}
   */
  void getConfig(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["platform"] = SUNSHINE_PLATFORM;
    add_version_info(output_tree);

    auto vars = config::parse_config(file_handler::read_file(config::sunshine.config_file.c_str()));

    for (auto &[name, value] : vars) {
      output_tree[name] = std::move(value);
    }
    add_encoder_info(output_tree, video::probed_encoder_name(), nvenc::last_encoder_engine_count.load());
#ifdef _WIN32
    add_virtual_input_info(output_tree, platf::virtualhid_driver_installed(), platf::vigembus_installed());
#endif

    send_response(response, output_tree);
  }

  const std::string &boot_id() {
    static const std::string id = uuid_util::uuid_t::generate().string();
    return id;
  }

  /**
   * @brief Report that Sunshine is running, and which process answers. This endpoint does not require a login.
   *
   * The response is `{"status": true, "boot_id": "<uuid>"}` and is never cached.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/health| GET| null}
   */
  void getHealth(const resp_https_t &response, const req_https_t &request) {
    const auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    if (net::from_address(address) > http::origin_web_ui_allowed) {
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return;
    }

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["boot_id"] = boot_id();

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("Cache-Control", "no-store");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(output_tree.dump(), headers);
  }

  /**
   * @brief Get the locale setting. This endpoint does not require authentication.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/configLocale| GET| null}
   */
  void getLocale(const resp_https_t &response, const req_https_t &request) {
    // we need to return the locale whether authenticated or not

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["locale"] = config::sunshine.locale;
    send_response(response, output_tree);
  }

  /**
   * @brief Save the configuration settings.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "key": "value"
   * }
   * @endcode
   *
   * @attention{It is recommended to ONLY save the config settings that differ from the default behavior.}
   *
   * @api_examples{/api/config| POST| {"key":"value"}}
   */
  void saveConfig(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      // TODO: Input Validation
      std::stringstream config_stream;
      nlohmann::json output_tree;
      nlohmann::json input_tree = nlohmann::json::parse(ss);
      for (const auto &[k, v] : input_tree.items()) {
        if (v.is_null() || (v.is_string() && v.get<std::string>().empty())) {
          continue;
        }

        // v.dump() will dump valid json, which we do not want for strings in the config, right now
        // we should migrate the config file to straight JSON and get rid of all this nonsense
        config_stream << k << " = " << (v.is_string() ? v.get<std::string>() : v.dump()) << std::endl;
      }
      file_handler::write_file(config::sunshine.config_file.c_str(), config_stream.str());
      output_tree["status"] = true;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveConfig: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Get an application's image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @note{The index in the url path is the application index.}
   *
   * @api_examples{/api/covers/9999 | GET| null}
   */
  void getCover(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      const int index = std::stoi(request->path_match[1]);
      if (!check_app_index(response, request, index)) {
        return;
      }

      std::string file = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json file_tree = nlohmann::json::parse(file);
      auto &apps = file_tree["apps"];

      auto &app = apps[index];

      // Get the image path from the app configuration
      std::string app_image_path;
      if (app.contains("image-path") && !app["image-path"].is_null()) {
        app_image_path = app["image-path"];
      }

      // Use validate_app_image_path to resolve and validate the path
      // This handles extension validation, PNG signature validation, and path resolution
      std::string validated_path = proc::validate_app_image_path(app_image_path);

      // Check if we got the default image path (means validation failed or no image configured)
      if (validated_path == DEFAULT_APP_IMAGE_PATH) {
        BOOST_LOG(debug) << "Application at index " << index << " does not have a valid cover image";
        not_found(response, request, "Cover image not found");
        return;
      }

      // Open and stream the validated file
      std::ifstream in(validated_path, std::ios::binary);
      if (!in) {
        BOOST_LOG(warning) << "Unable to read cover image file: " << validated_path;
        bad_request(response, request, "Unable to read cover image file");
        return;
      }

      SimpleWeb::CaseInsensitiveMultimap headers;
      headers.emplace("Content-Type", "image/png");
      headers.emplace("X-Frame-Options", "DENY");
      headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");

      response->write(SimpleWeb::StatusCode::success_ok, in, headers);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "GetCover: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Upload a cover image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "key": "igdb_<game_id>",
   *   "url": "https://images.igdb.com/igdb/image/upload/t_cover_big_2x/<slug>.png"
   * }
   * @endcode
   *
   * @api_examples{/api/covers/upload| POST| {"key":"igdb_1234","url":"https://images.igdb.com/igdb/image/upload/t_cover_big_2x/abc123.png"}}
   */
  void uploadCover(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      nlohmann::json output_tree;
      nlohmann::json input_tree = nlohmann::json::parse(ss);

      std::string key = input_tree.value("key", "");
      if (key.empty()) {
        bad_request(response, request, "Cover key is required");
        return;
      }
      std::string url = input_tree.value("url", "");

      const std::string coverdir = platf::appdata().string() + "/covers/";
      file_handler::make_directory(coverdir);

      std::basic_string path = coverdir + http::url_escape(key) + ".png";
      if (!url.empty()) {
        if (http::url_get_host(url) != "images.igdb.com") {
          bad_request(response, request, "Only images.igdb.com is allowed");
          return;
        }
        if (!http::download_file(url, path)) {
          bad_request(response, request, "Failed to download cover");
          return;
        }
      } else {
        auto data = SimpleWeb::Crypto::Base64::decode(input_tree.value("data", ""));

        std::ofstream imgfile(path);
        imgfile.write(data.data(), static_cast<int>(data.size()));
      }
      output_tree["status"] = true;
      output_tree["path"] = path;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "UploadCover: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Get the logs from the log file.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/logs| GET| null}
   */
  void getLogs(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(config::sunshine.log_file.c_str());
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/plain");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, content, headers);
  }

  /**
   * @brief List the stored session traces, newest first.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/traces| GET| null}
   */
  void getTraces(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json traces = nlohmann::json::array();
    for (const auto &trace : session_trace::list(session_trace::default_root())) {
      traces.push_back({
        {"name", trace.name},
        {"manifest", trace.manifest},
        {"summary", trace.summary},
        {"files", trace.files},
        {"bytes", trace.bytes},
      });
    }
    send_response(response, {{"status", true}, {"traces", traces}});
  }

  /**
   * @brief Download a stored session trace as a zip file.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/traces/20261129-153012-nr200-1a2b3c4d/zip| GET| null}
   */
  void getTraceZip(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    const std::string name = request->path_match[1];
    const auto folder = session_trace::find(session_trace::default_root(), name);
    if (!folder) {
      not_found(response, request, "Session trace not found");
      return;
    }

    const auto zip = session_trace::zip_folder(*folder);
    if (!zip) {
      bad_request(response, request, "Unable to read the session trace");
      return;
    }

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/zip");
    headers.emplace("Content-Disposition", std::format("attachment; filename=\"sunshine-trace-{}.zip\"", name));
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, *zip, headers);
  }

  /**
   * @brief Get the content type a session trace's file is served with.
   *
   * @param path The file.
   * @return A type for the file's extension, plain text for logs, CSVs and anything unknown.
   */
  std::string trace_file_type(const std::filesystem::path &path) {
    auto extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    if (extension == ".html" || extension == ".htm") {
      return "text/html; charset=utf-8";
    }
    if (extension == ".json") {
      return "application/json";
    }
    if (extension == ".png") {
      return "image/png";
    }
    if (extension == ".jpg" || extension == ".jpeg") {
      return "image/jpeg";
    }
    if (extension == ".svg") {
      return "image/svg+xml";
    }
    return "text/plain; charset=utf-8";
  }

  /**
   * @brief Get a file from a stored session trace, such as the report of a latency test a plugin attached.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * Pages are served sandboxed: their scripts run, but as another origin, so they can't use the web UI's API.
   *
   * @api_examples{/api/traces/20261129-153012-nr200-1a2b3c4d/files/attachments/latency-test/run/run.report.html| GET| null}
   */
  void getTraceFile(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    const std::string name = request->path_match[1];
    const std::string relative = request->path_match[2];
    const auto path = session_trace::find_file(session_trace::default_root(), name, relative);
    if (!path) {
      not_found(response, request, "File not found");
      return;
    }

    std::ifstream in(*path, std::ios::binary);
    if (!in) {
      not_found(response, request, "File not found");
      return;
    }
    std::ostringstream content;
    content << in.rdbuf();

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", trace_file_type(*path));
    headers.emplace("X-Content-Type-Options", "nosniff");
    headers.emplace("Content-Security-Policy", "sandbox allow-scripts allow-popups; default-src 'none'; img-src 'self' data: blob:; style-src 'unsafe-inline'; script-src 'unsafe-inline'; frame-ancestors 'self'");
    response->write(SimpleWeb::StatusCode::success_ok, content.str(), headers);
  }

  /**
   * @brief Run the plugins that add to session traces again for a stored session, such as after one failed.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/traces/20261129-153012-nr200-1a2b3c4d/plugins| POST| null}
   */
  void rerunTracePlugins(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    const std::string name = request->path_match[1];
    if (!session_trace::complete_again(session_trace::default_root(), name)) {
      not_found(response, request, "Session trace not found");
      return;
    }
    send_response(response, {{"status", true}});
  }

  /**
   * @brief Delete a stored session trace.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/traces/20261129-153012-nr200-1a2b3c4d| DELETE| null}
   */
  void deleteTrace(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    const std::string name = request->path_match[1];
    if (!session_trace::remove(session_trace::default_root(), name)) {
      not_found(response, request, "Session trace not found");
      return;
    }
    send_response(response, {{"status", true}});
  }

  /**
   * @brief Update existing credentials.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "currentUsername": "Current Username",
   *   "currentPassword": "Current Password",
   *   "newUsername": "New Username",
   *   "newPassword": "New Password",
   *   "confirmNewPassword": "Confirm New Password"
   * }
   * @endcode
   *
   * @api_examples{/api/password| POST| {"currentUsername":"admin","currentPassword":"admin","newUsername":"admin","newPassword":"admin","confirmNewPassword":"admin"}}
   */
  void savePassword(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!config::sunshine.username.empty() && !authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::vector<std::string> errors = {};
    std::stringstream ss;
    std::stringstream config_stream;
    ss << request->content.rdbuf();
    try {
      // TODO: Input Validation
      nlohmann::json output_tree;
      nlohmann::json input_tree = nlohmann::json::parse(ss);
      std::string username = input_tree.value("currentUsername", "");
      std::string newUsername = input_tree.value("newUsername", "");
      std::string password = input_tree.value("currentPassword", "");
      std::string newPassword = input_tree.value("newPassword", "");
      std::string confirmPassword = input_tree.value("confirmNewPassword", "");
      if (newUsername.empty()) {
        newUsername = username;
      }
      SimpleWeb::CaseInsensitiveMultimap extra_headers;
      if (newUsername.empty()) {
        errors.emplace_back("Invalid Username");
      } else {
        const bool first_setup = config::sunshine.username.empty();
        if (first_setup || webui_auth::check_credentials(username, password)) {
          if (newPassword.empty() || newPassword != confirmPassword) {
            errors.emplace_back("Password Mismatch");
          } else {
            const auto current_session = request_session_id(request);
            http::save_user_creds(config::sunshine.credentials_file, newUsername, newPassword);
            http::reload_user_creds(config::sunshine.credentials_file);
            webui_auth::clear_credential_cache();

            // Other browsers must log in with the new password; this one stays logged in
            webui_auth::sessions().revoke_all_except(current_session.value_or(""));
            if (first_setup) {
              const auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
              const auto user_agent = request->header.find("User-Agent");
              const auto token = webui_auth::sessions().create(config::sunshine.username, false, address, user_agent == request->header.end() ? "" : user_agent->second);
              extra_headers.emplace("Set-Cookie", webui_auth::session_cookie(session_cookie_name(), token, false));
            }
            output_tree["status"] = true;
          }
        } else {
          errors.emplace_back("Invalid Current Credentials");
        }
      }

      if (!errors.empty()) {
        // join the errors array
        std::string error = std::accumulate(errors.begin(), errors.end(), std::string(), [](const std::string &a, const std::string &b) {
          return a.empty() ? b : a + ", " + b;
        });
        bad_request(response, request, error);
        return;
      }

      send_response(response, output_tree, extra_headers);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SavePassword: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  void getLoginPage(const resp_https_t &response, const req_https_t &request) {
    if (config::sunshine.username.empty()) {
      send_redirect(response, request, "/welcome");
      return;
    }
    if (request_session_id(request)) {
      send_redirect(response, request, "/");
      return;
    }
    getPage(response, request, "login.html", false, false);
  }

  /**
   * @brief Log in with a username and password, starting a session.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/login| POST| {"username":"admin","password":"admin","remember":false}}
   */
  void login(const resp_https_t &response, const req_https_t &request) {
    const auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    if (net::from_address(address) > http::origin_web_ui_allowed) {
      BOOST_LOG(info) << "Web UI: ["sv << address << "] -- denied"sv;
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return;
    }

    // Requiring JSON makes a cross-site login need a CORS preflight, which Sunshine never allows
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (config::sunshine.username.empty()) {
      bad_request(response, request, "No credentials have been set up");
      return;
    }
    if (const auto wait = webui_auth::login_limiter().retry_after(address); wait > std::chrono::seconds::zero()) {
      send_too_many_requests(response, request, wait);
      return;
    }

    std::string username;
    std::string password;
    bool remember = false;
    try {
      std::stringstream ss;
      ss << request->content.rdbuf();
      const auto input = nlohmann::json::parse(ss);
      username = input.value("username", "");
      password = input.value("password", "");
      remember = input.value("remember", false);
    } catch (const std::exception &e) {
      bad_request(response, request, e.what());
      return;
    }

    if (!webui_auth::check_credentials(username, password)) {
      webui_auth::login_limiter().failure(address);
      BOOST_LOG(warning) << "Web UI: ["sv << address << "] -- login failed"sv;

      constexpr auto code = SimpleWeb::StatusCode::client_error_unauthorized;
      nlohmann::json tree;
      tree["status_code"] = code;
      tree["status"] = false;
      tree["error"] = "Invalid username or password";
      const SimpleWeb::CaseInsensitiveMultimap headers {
        {"Content-Type", "application/json"},
        {"X-Frame-Options", "DENY"},
        {"Content-Security-Policy", "frame-ancestors 'none';"}
      };
      response->write(code, tree.dump(), headers);
      return;
    }
    webui_auth::login_limiter().success(address);

    // Replace a password hash in an older, weaker format now that the password is at hand
    if (webui_auth::needs_rehash(config::sunshine.password) && http::save_user_creds(config::sunshine.credentials_file, config::sunshine.username, password) == 0) {
      http::reload_user_creds(config::sunshine.credentials_file);
      BOOST_LOG(info) << "Web UI: upgraded the stored password hash"sv;
    }

    const auto user_agent = request->header.find("User-Agent");
    const auto token = webui_auth::sessions().create(config::sunshine.username, remember, address, user_agent == request->header.end() ? "" : user_agent->second);
    BOOST_LOG(info) << "Web UI: ["sv << address << "] -- logged in"sv;

    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree, {{"Set-Cookie", webui_auth::session_cookie(session_cookie_name(), token, remember)}});
  }

  /**
   * @brief End the browser's session.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/logout| POST| {}}
   */
  void logout(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (const auto token = request_session_token(request)) {
      webui_auth::sessions().revoke(*token);
    }

    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree, {{"Set-Cookie", webui_auth::clear_session_cookie(session_cookie_name())}});
  }

  /**
   * @brief List client pairing requests that are waiting for PIN approval.
   *
   * @api_examples{/api/pin| GET| null}
   */
  void getPendingPairings(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["pairings"] = nlohmann::json::array();
    for (const auto &pairing : nvhttp::get_pending_pairings()) {
      output_tree["pairings"].push_back({
        {"id", pairing.id},
        {"name", pairing.name},
        {"address", pairing.address},
      });
    }
    send_response(response, output_tree);
  }

  /**
   * @brief Cancel a client pairing request that is waiting for PIN approval.
   * The body for the delete request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "pairing_id": "<pairing_id>"
   * }
   * @endcode
   *
   * @api_examples{/api/pin| DELETE| {"pairing_id":"0123456789abcdef0123456789abcdef"}}
   */
  void cancelPairing(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    const std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      const nlohmann::json input_tree = nlohmann::json::parse(ss);
      const std::string pairing_id = input_tree.value("pairing_id", "");
      if (!nvhttp::is_valid_pairing_id(pairing_id)) {
        bad_request(response, request, "pairing_id must contain exactly 32 hexadecimal characters");
        return;
      }

      nlohmann::json output_tree;
      output_tree["status"] = nvhttp::cancel_pairing(pairing_id);
      send_response(response, output_tree);
    } catch (nlohmann::json::exception &e) {
      BOOST_LOG(warning) << "CancelPairing: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Submit a PIN and return whether the selected client completes pairing.
   *
   * The request remains open for up to the configured `ping_timeout` while
   * Moonlight completes the cryptographic handshake. A wrong PIN, protocol
   * failure, cancellation, or timeout returns `{"status":false}`.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "pairing_id": "<pairing_id>",
   *   "pin": "<pin>",
   *   "name": "Friendly Client Name"
   * }
   * @endcode
   *
   * @api_examples{/api/pin| POST| {"pairing_id":"0123456789abcdef0123456789abcdef","pin":"1234","name":"My PC"}}
   */
  void savePin(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      nlohmann::json output_tree;
      nlohmann::json input_tree = nlohmann::json::parse(ss);
      const std::string name = input_tree.value("name", "");
      const std::string pairing_id = input_tree.value("pairing_id", "");
      const std::string pin = input_tree.value("pin", "");
      if (!nvhttp::is_valid_pairing_id(pairing_id)) {
        bad_request(response, request, "pairing_id must contain exactly 32 hexadecimal characters");
        return;
      }
      if (!nvhttp::is_valid_pairing_pin(pin)) {
        bad_request(response, request, "PIN must contain exactly 4 numeric digits");
        return;
      }
      if (!nvhttp::is_valid_pairing_name(name)) {
        bad_request(response, request, "Client name must contain between 1 and 128 bytes");
        return;
      }

      output_tree["status"] = nvhttp::pin(pairing_id, pin, name);
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SavePin: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Start restoring the displays, or report how the latest restore went.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * POST ends any session, runs the plugins' restore displays scripts, clears Sunshine's saved display settings and
   * turns on every connected display, in the background. Its `started` is `false` when a restore was running already.
   * GET returns `running` and the `steps` of the latest finished restore, each with `kind` (`session`, `plugin`,
   * `settings` or `displays`), `ok`, and when set `name` (the plugin's) and `error`.
   *
   * @api_examples{/api/restore-displays| POST| null}
   */
  void restoreDisplays(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    if (request->method == "GET") {
      output_tree = display_restore::status();
    } else {
      std::string client_id = get_client_id(request);
      if (!validate_csrf_token(response, request, client_id)) {
        return;
      }
      output_tree["started"] = display_restore::start();
    }
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Reset the display device persistence.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/reset-display-device-persistence| POST| null}
   */
  void resetDisplayDevicePersistence(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = display_device::reset_persistence();
    send_response(response, output_tree);
  }

  /**
   * @brief Authenticate a Web UI request and delete the saved XDG Portal restore token.
   * @details On platforms without XDG Portal capture, this operation succeeds without changing the filesystem.
   *
   * @param response HTTP response used for authentication, CSRF, and status output.
   * @param request HTTP request carrying the client identity and CSRF token.
   *
   * @api_examples{/api/reset-portal-token| POST| null}
   */
  void resetPortalToken(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    bool status = true;
#if defined(linux) || defined(__FreeBSD__)
    std::error_code ec;
    fs::remove(portal_token_path_provider()(), ec);
    if (ec) {
      BOOST_LOG(error) << "Failed to delete XDG Portal restore token: "sv << ec.message();
      status = false;
    }
#endif

    nlohmann::json output_tree;
    output_tree["status"] = status;
    send_response(response, output_tree);
  }

  /**
   * @brief Authenticate a Web UI request and restart the Sunshine process.
   *
   * @param response HTTP response used for authentication or CSRF failures.
   * @param request HTTP request carrying the client identity and CSRF token, and optionally the boot ID of the
   *                process to restart as `{"boot_id": "<uuid>"}`.
   *
   * @api_examples{/api/restart| POST| {"boot_id": "3f2b9c1e-7d4a-4e8b-9c1f-2a6d5e8b7c90"}}
   */
  void restart(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    // A request for an earlier process is a browser re-sending it after that process exited: this one is already new
    std::stringstream ss;
    ss << request->content.rdbuf();
    if (const auto body = ss.str(); !body.empty()) {
      nlohmann::json input;
      try {
        input = nlohmann::json::parse(body);
      } catch (const nlohmann::json::exception &) {
        bad_request(response, request, "Invalid JSON");
        return;
      }
      if (!input.is_object()) {
        bad_request(response, request, "The request must be an object");
        return;
      }
      if (const auto id = input.find("boot_id"); id != input.end()) {
        if (!id->is_string()) {
          bad_request(response, request, "'boot_id' must be a string");
          return;
        }
        if (id->get<std::string>() != boot_id()) {
          BOOST_LOG(info) << "Web UI: ignoring a restart meant for an earlier Sunshine process"sv;
          nlohmann::json tree;
          tree["status_code"] = SimpleWeb::StatusCode::client_error_conflict;
          tree["status"] = false;
          tree["error"] = "Sunshine has already restarted";
          SimpleWeb::CaseInsensitiveMultimap headers;
          headers.emplace("Content-Type", "application/json");
          headers.emplace("X-Frame-Options", "DENY");
          headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
          response->write(SimpleWeb::StatusCode::client_error_conflict, tree.dump(), headers);
          return;
        }
      }
    }

    // Answer before exiting: a browser re-sends a request whose connection closes without an answer, which would
    // restart the next Sunshine as soon as it starts
    nlohmann::json tree;
    tree["status"] = true;
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("Connection", "close");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(tree.dump(), headers);
    response->send([](const SimpleWeb::error_code &) {
      // We may not return from this call
      restart_function()();
    });
  }

  /**
   * @brief Checks whether a directory entry qualifies as an executable file.
   * @param entry The directory entry to check.
   * @param status The cached file status for the entry.
   * @return True if the file should be included in an executable-type listing.
   */
  bool is_browsable_executable([[maybe_unused]] const fs::directory_entry &entry, [[maybe_unused]] const fs::file_status &status) {
#ifdef _WIN32
    auto ext = entry.path().extension().string();
    boost::algorithm::to_lower(ext);
    return ext == ".exe" || ext == ".bat" || ext == ".cmd" || ext == ".com" || ext == ".ps1";
#else
    const auto perms = status.permissions();
    return (perms & fs::perms::owner_exec) != fs::perms::none ||
           (perms & fs::perms::group_exec) != fs::perms::none ||
           (perms & fs::perms::others_exec) != fs::perms::none;
#endif
  }

#ifdef _WIN32
  /**
   * @brief Builds a JSON array of available Windows drive letters.
   * @return JSON array of drive-letter entries.
   */
  nlohmann::json get_windows_drives() {
    nlohmann::json entries = nlohmann::json::array();
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
      if (drives & (1 << i)) {
        const auto drive_letter = static_cast<char>('A' + i);
        const auto drive_path = std::string(1, drive_letter) + ":\\";
        nlohmann::json entry;
        entry["name"] = drive_path;
        entry["type"] = "directory";
        entry["path"] = drive_path;
        entries.push_back(entry);
      }
    }
    return entries;
  }
#endif

  /**
   * @brief Lists, filters, and sorts the entries of a directory for the browse API.
   * @param dir_path The directory to list.
   * @param type_str Filter type: "directory", "executable", "file", or "any".
   * @return Sorted JSON array of entry objects with name/type/path fields.
   */
  nlohmann::json build_browse_entries(const fs::path &dir_path, const std::string &type_str) {
    nlohmann::json entries = nlohmann::json::array();

    std::error_code iter_ec;
    for (auto it = fs::directory_iterator(dir_path, fs::directory_options::skip_permission_denied, iter_ec);
         !iter_ec && it != fs::directory_iterator();
         it.increment(iter_ec)) {
      try {
        const auto status = it->status();
        const bool is_dir = fs::is_directory(status);

        if (const bool is_regular = fs::is_regular_file(status); !is_dir && !is_regular) {
          continue;
        }

        // Apply type filter (directories are always included for navigation)
        if (type_str == "directory" && !is_dir) {
          continue;
        }

        if (type_str == "executable" && !is_dir && !is_browsable_executable(*it, status)) {
          continue;
        }

        nlohmann::json file_entry;
        file_entry["name"] = it->path().filename().string();
        file_entry["path"] = it->path().string();
        file_entry["type"] = is_dir ? "directory" : "file";
        entries.push_back(file_entry);
      } catch (const fs::filesystem_error &e) {
        BOOST_LOG(debug) << "BrowseDirectory: skipping entry due to error: "sv << e.what();
      }
    }

    if (iter_ec) {
      BOOST_LOG(debug) << "BrowseDirectory: directory iteration error: "sv << iter_ec.message();
    }

    // Sort: directories first, then files; both case-insensitively alphabetical
    std::sort(entries.begin(), entries.end(), [](const nlohmann::json &a, const nlohmann::json &b) {
      const bool a_dir = (a["type"] == "directory");
      if (const bool b_dir = (b["type"] == "directory"); a_dir != b_dir) {
        return a_dir && !b_dir;
      }
      auto a_name = a["name"].get<std::string>();
      auto b_name = b["name"].get<std::string>();
      boost::algorithm::to_lower(a_name);
      boost::algorithm::to_lower(b_name);
      return a_name < b_name;
    });

    return entries;
  }

  /**
   * @brief Browse the server filesystem.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @note On Windows, an empty or root path returns the list of available drive letters.
   * @note On non-Windows, an empty path defaults to the filesystem root ("/").
   *
   * @api_examples{/api/browse?path=/home/user&type=directory| GET| null}
   */
  void browseDirectory(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      const auto query_params = request->parse_query_string();

      std::string path_str;
      if (const auto path_it = query_params.find("path"); path_it != query_params.end()) {
        path_str = path_it->second;
      }

      std::string type_str = "any";
      if (const auto type_it = query_params.find("type"); type_it != query_params.end() && !type_it->second.empty()) {
        type_str = type_it->second;
      }

      nlohmann::json output_tree;

#ifdef _WIN32
      // On Windows with an empty or root path, return the list of available drive letters
      if (path_str.empty() || path_str == "/" || path_str == "\\") {
        output_tree["path"] = "";
        output_tree["parent"] = "";
        output_tree["entries"] = get_windows_drives();
        send_response(response, output_tree);
        return;
      }
#else
      // On non-Windows, default an empty path to the filesystem root
      if (path_str.empty()) {
        path_str = "/";
      }
#endif

      // Normalize the path
      fs::path dir_path = fs::weakly_canonical(fs::path(path_str));

      // If the path points to a file, use its parent directory
      std::error_code ec;
      if (fs::is_regular_file(dir_path, ec)) {
        dir_path = dir_path.parent_path();
      }

      // If the path doesn't exist, try the parent
      if (!fs::exists(dir_path, ec)) {
        dir_path = dir_path.parent_path();
      }

      if (!fs::is_directory(dir_path, ec)) {
        bad_request(response, request, "Path is not a directory");
        return;
      }

      output_tree["path"] = dir_path.string();

      // Determine the parent path for the "Up" navigation
      const fs::path parent = dir_path.parent_path();
#ifdef _WIN32
      // At a drive root (e.g., C:\) the parent equals itself; signal the drive list with an empty string
      output_tree["parent"] = (parent == dir_path) ? "" : parent.string();
#else
      output_tree["parent"] = parent.string();
#endif

      output_tree["entries"] = build_browse_entries(dir_path, type_str);
      send_response(response, output_tree);
    } catch (const fs::filesystem_error &e) {
      BOOST_LOG(warning) << "BrowseDirectory: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Send the response for a rejected plugin request.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param result Outcome returned by the plugin registry.
   * @param error Reason for the rejection.
   */
  void send_plugin_error(const resp_https_t &response, const req_https_t &request, plugins::result_e result, const std::string &error) {
    if (result == plugins::result_e::not_found) {
      not_found(response, request, error);
    } else {
      bad_request(response, request, error);
    }
  }

  /**
   * @brief Read the plugin ID from a JSON request body.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param body Receives the parsed body.
   * @return The plugin ID, or `std::nullopt` after sending an error response.
   */
  std::optional<std::string> read_plugin_request(const resp_https_t &response, const req_https_t &request, nlohmann::json &body) {
    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      body = nlohmann::json::parse(ss);
    } catch (const nlohmann::json::exception &) {
      bad_request(response, request, "Invalid plugin request");
      return std::nullopt;
    }
    if (!body.is_object() || !body.contains("id") || !body["id"].is_string()) {
      bad_request(response, request, "Plugin id is required");
      return std::nullopt;
    }
    return body["id"].get<std::string>();
  }

  /**
   * @brief Get the list of plugins with their state and options.
   *
   * Each plugin includes `installed_version`, the version whose install script last succeeded, and
   * `needs_reinstall`, which is `true` when that differs from `version`. Such a plugin doesn't run for streams
   * until it's reinstalled with `/api/plugins/install`. A custom plugin's `origin` is the folder or update feed it was
   * last imported from with `/api/plugins/import`, or empty. `bundled_version` is the version that ships with Sunshine
   * when a bundled plugin runs from a downloaded update, or empty.
   *
   * `can_check_updates` tells whether `/api/plugins/check-updates` has anything to check, and `updates_due` whether the
   * web UI should call it by itself, which it does at most once a day.
   *
   * @api_examples{/api/plugins| GET| null}
   */
  void getPlugins(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["plugins"] = plugins::list();
    output_tree["custom_dir"] = fs::absolute(plugins::current_paths().custom_dir).make_preferred().string();
    output_tree["can_check_updates"] = plugins::can_check_for_updates();
#ifdef SUNSHINE_DISABLE_UPDATE_CHECK
    output_tree["updates_due"] = false;
#else
    output_tree["updates_due"] = plugins::update_check_due();
#endif
    output_tree["guide_path"] = fs::absolute(plugins::guide_file()).make_preferred().string();
    send_response(response, output_tree);
  }

  /**
   * @brief Activate or deactivate a plugin and set its options.
   * The body for the post request should be JSON serialized in the following format,
   * where `active` and `options` are each optional:
   * @code{.json}
   * {
   *   "id": "virtual-display",
   *   "active": true,
   *   "options": {
   *     "fps_multiplier": 2
   *   }
   * }
   * @endcode
   *
   * When `applying` is true in the response, the plugin's apply script is running and the options are saved only
   * if it succeeds. Poll the plugin list for the outcome of its `apply` task.
   *
   * @api_examples{/api/plugins/config| POST| {"id":"virtual-display","active":true}}
   */
  void savePluginConfig(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nlohmann::json body;
    const auto id = read_plugin_request(response, request, body);
    if (!id) {
      return;
    }

    std::optional<bool> active;
    if (body.contains("active")) {
      if (!body["active"].is_boolean()) {
        bad_request(response, request, "'active' must be a boolean");
        return;
      }
      active = body["active"].get<bool>();
    }
    std::optional<nlohmann::json> options;
    if (body.contains("options")) {
      options = body["options"];
    }

    std::string error;
    bool applying = false;
    if (const auto result = plugins::configure(*id, active, options, error, &applying); result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    proc::refresh(config::stream.file_apps);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["applying"] = applying;
    send_response(response, output_tree);
  }

  /**
   * @brief List the plugin options and plugins each client overrides.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The response is JSON in the following format, where `active` and `options` are each optional:
   * @code{.json}
   * {
   *   "status": true,
   *   "clients": {
   *     "<uuid>": {
   *       "plugin-id": {
   *         "active": false,
   *         "options": {
   *           "option-id": "value"
   *         }
   *       }
   *     }
   *   }
   * }
   * @endcode
   *
   * @api_examples{/api/clients/plugin-options| GET| null}
   */
  void getClientPluginOptions(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["clients"] = plugins::client_overrides();
    send_response(response, output_tree);
  }

  /**
   * @brief Replace the plugin options and plugins a client overrides.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The body for the post request should be JSON serialized in the following format, where `active` and `options`
   * are each optional. `"active": false` turns the plugin off for the client's streams. Plugins left out lose the
   * client's overrides.
   * @code{.json}
   * {
   *   "uuid": "<uuid>",
   *   "plugins": {
   *     "plugin-id": {
   *       "active": false,
   *       "options": {
   *         "option-id": "value"
   *       }
   *     }
   *   }
   * }
   * @endcode
   *
   * @api_examples{/api/clients/plugin-options| POST| {"uuid":"<uuid>","plugins":{"stadia-controller":{"options":{"audio":"system"}}}}}
   */
  void saveClientPluginOptions(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    nlohmann::json body;
    try {
      body = nlohmann::json::parse(ss);
    } catch (const nlohmann::json::exception &e) {
      bad_request(response, request, e.what());
      return;
    }
    if (!body.is_object() || !body.contains("uuid") || !body["uuid"].is_string() || body["uuid"].get<std::string>().empty()) {
      bad_request(response, request, "'uuid' is required");
      return;
    }
    const auto uuid = body["uuid"].get<std::string>();
    if (nvhttp::get_cert_by_uuid(uuid).empty()) {
      not_found(response, request, "client not found");
      return;
    }

    std::string error;
    if (const auto result = plugins::set_client_overrides(uuid, body.value("plugins", nlohmann::json::object()), error); result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Start installing or uninstalling a plugin.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param action Operation to start.
   */
  void startPluginTask(const resp_https_t &response, const req_https_t &request, plugins::action_e action) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nlohmann::json body;
    const auto id = read_plugin_request(response, request, body);
    if (!id) {
      return;
    }

    bool activate = false;
    if (body.contains("activate")) {
      if (!body["activate"].is_boolean()) {
        bad_request(response, request, "'activate' must be a boolean");
        return;
      }
      activate = body["activate"].get<bool>();
    }

    std::string error;
    if (const auto result = plugins::start_task(*id, action, error, activate); result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    if (action == plugins::action_e::uninstall) {
      // Uninstalling deactivates the plugin right away.
      proc::refresh(config::stream.file_apps);
    }

    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Start installing a plugin. Poll `/api/plugins` for the result.
   * Installing a plugin that is already installed runs its install script again, which is how a plugin that
   * reports `needs_reinstall` is reinstalled; it stays active if it was.
   * The body for the post request should be JSON serialized in the following format,
   * where the optional `activate` activates the plugin once the install succeeds:
   * @code{.json}
   * {
   *   "id": "virtual-display",
   *   "activate": true
   * }
   * @endcode
   *
   * @api_examples{/api/plugins/install| POST| {"id":"virtual-display","activate":true}}
   */
  void installPlugin(const resp_https_t &response, const req_https_t &request) {
    startPluginTask(response, request, plugins::action_e::install);
  }

  /**
   * @brief Deactivate a plugin and start uninstalling it. Poll `/api/plugins` for the result.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "id": "virtual-display"
   * }
   * @endcode
   *
   * @api_examples{/api/plugins/uninstall| POST| {"id":"virtual-display"}}
   */
  void uninstallPlugin(const resp_https_t &response, const req_https_t &request) {
    startPluginTask(response, request, plugins::action_e::uninstall);
  }

  /**
   * @brief Get the guide to writing plugins, as Markdown.
   *
   * @api_examples{/api/plugins/guide| GET| null}
   */
  void getPluginGuide(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::ifstream in {plugins::guide_file(), std::ios::binary};
    if (!in.is_open()) {
      not_found(response, request, "The plugin guide is not available");
      return;
    }
    std::stringstream ss;
    ss << in.rdbuf();

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/markdown; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, ss.str(), headers);
  }

  /**
   * @brief Get the output of the last install or uninstall of a plugin.
   *
   * @api_examples{/api/plugins/log?id=virtual-display| GET| null}
   */
  void getPluginLog(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    const auto query_params = request->parse_query_string();
    const auto id_it = query_params.find("id");
    if (id_it == query_params.end()) {
      bad_request(response, request, "Plugin id is required");
      return;
    }

    const auto content = plugins::read_log(id_it->second);
    if (!content) {
      not_found(response, request, std::format("plugin '{}' not found", id_it->second));
      return;
    }

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/plain; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, *content, headers);
  }

  /**
   * @brief Run one of a plugin's actions in the background. Poll `/api/plugins` for the result.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "id": "stadia-controller",
   *   "action": "test_start"
   * }
   * @endcode
   *
   * @api_examples{/api/plugins/action| POST| {"id":"stadia-controller","action":"test_start"}}
   */
  void runPluginAction(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nlohmann::json body;
    const auto id = read_plugin_request(response, request, body);
    if (!id) {
      return;
    }
    if (!body.contains("action") || !body["action"].is_string()) {
      bad_request(response, request, "'action' is required");
      return;
    }

    std::string error;
    if (const auto result = plugins::start_task(*id, plugins::action_e::run, error, false, body["action"].get<std::string>()); result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief List the values a plugin's choice option accepts, running the option's choices script.
   *
   * The response holds the manifest's choices followed by the script's:
   * @code{.json}
   * {
   *   "status": true,
   *   "choices": [
   *     {"value": "", "label": "Don't change"},
   *     {"value": "HDR Calibrated.icc", "label": "HDR Calibrated", "group": "Installed"}
   *   ]
   * }
   * @endcode
   *
   * @api_examples{/api/plugins/choices?id=hdr-control&option=profile| GET| null}
   */
  void getPluginChoices(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    const auto query_params = request->parse_query_string();
    const auto id_it = query_params.find("id");
    const auto option_it = query_params.find("option");
    if (id_it == query_params.end() || option_it == query_params.end()) {
      bad_request(response, request, "Plugin id and option are required");
      return;
    }

    std::vector<plugins::choice_t> choices;
    std::string error;
    if (const auto result = plugins::list_choices(id_it->second, option_it->second, choices, error); result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["choices"] = plugins::choices_json(choices);
    send_response(response, output_tree);
  }

  /**
   * @brief Get a plugin's status, running its status script.
   *
   * The script's status is returned as it wrote it, except that each notice holds exactly `level`, `title`, `text`,
   * `href` and `action`:
   * @code{.json}
   * {
   *   "status": true,
   *   "result": {
   *     "version": "1.2.3",
   *     "notices": [
   *       {"level": "warning", "title": "Driver outdated", "text": "Update it.", "href": "./plugins", "action": "Open"}
   *     ]
   *   }
   * }
   * @endcode
   *
   * @api_examples{/api/plugins/status?id=virtual-hid| GET| null}
   */
  void getPluginStatus(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    const auto query_params = request->parse_query_string();
    const auto id_it = query_params.find("id");
    if (id_it == query_params.end()) {
      bad_request(response, request, "Plugin id is required");
      return;
    }

    nlohmann::json result;
    std::string error;
    if (const auto outcome = plugins::plugin_status(id_it->second, result, error); outcome != plugins::result_e::ok) {
      send_plugin_error(response, request, outcome, error);
      return;
    }

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["result"] = std::move(result);
    send_response(response, output_tree);
  }

  /**
   * @brief Get the notices of every installed, active plugin with a status script, for the home page.
   *
   * The status scripts run at the same time, and a plugin whose script fails adds nothing:
   * @code{.json}
   * {
   *   "status": true,
   *   "notices": [
   *     {
   *       "plugin": "virtual-hid",
   *       "plugin_name": "Virtual HID Driver",
   *       "level": "warning",
   *       "title": "Driver outdated",
   *       "text": "Update it.",
   *       "href": "./plugins",
   *       "action": "Open"
   *     }
   *   ]
   * }
   * @endcode
   *
   * @api_examples{/api/plugins/notices| GET| null}
   */
  void getPluginNotices(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["notices"] = plugins::plugin_notices();
    send_response(response, output_tree);
  }

  /**
   * @brief Get a plugin's panel page, shown in a frame on the plugin's card.
   *
   * Unlike every other response, the page may be framed by Sunshine's own pages (and no others).
   *
   * @api_examples{/api/plugins/panel?id=stadia-controller| GET| null}
   */
  void getPluginPanel(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    const auto query_params = request->parse_query_string();
    const auto id_it = query_params.find("id");
    if (id_it == query_params.end()) {
      bad_request(response, request, "Plugin id is required");
      return;
    }
    const auto file = plugins::panel_file(id_it->second);
    std::ifstream in;
    if (file) {
      in.open(*file, std::ios::binary);
    }
    if (!file || !in.is_open()) {
      not_found(response, request, std::format("plugin '{}' has no panel", id_it->second));
      return;
    }
    std::stringstream ss;
    ss << in.rdbuf();

    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "SAMEORIGIN");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'self';");
    headers.emplace("Cache-Control", "no-store");
    response->write(SimpleWeb::StatusCode::success_ok, ss.str(), headers);
  }

  /**
   * @brief How long a streamed panel request stays open before Sunshine ends it.
   *
   * The web server closes a response once its content timeout (300 s) passes, so streams end a little
   * earlier on their own terms; an `EventSource` in the panel reconnects by itself.
   */
  constexpr auto plugin_stream_duration = std::chrono::minutes(4);

  /**
   * @brief Send the outcome of a collected panel request: the service's response, or why there is none.
   *
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param result Outcome of the request.
   * @param proxied The service's response when `result` is `ok`.
   * @param error Reason when `result` is not `ok`.
   */
  void write_proxied_response(const resp_https_t &response, const req_https_t &request, plugins::result_e result, const plugins::proxy_response_t &proxied, const std::string &error) {
    if (result == plugins::result_e::unavailable) {
      nlohmann::json tree;
      tree["status_code"] = 502;
      tree["status"] = false;
      tree["error"] = error;
      SimpleWeb::CaseInsensitiveMultimap headers;
      headers.emplace("Content-Type", "application/json");
      headers.emplace("X-Frame-Options", "DENY");
      headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
      headers.emplace("Cache-Control", "no-store");
      response->write(SimpleWeb::StatusCode::server_error_bad_gateway, tree.dump(), headers);
      return;
    }
    if (result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    // Statuses SimpleWeb has no name for are reported as a bad gateway.
    auto code = static_cast<SimpleWeb::StatusCode>(proxied.status);
    if (!SimpleWeb::status_code_strings().contains(code)) {
      code = SimpleWeb::StatusCode::server_error_bad_gateway;
    }
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", proxied.content_type.empty() ? "application/octet-stream" : proxied.content_type);
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none'; sandbox;");
    headers.emplace("X-Content-Type-Options", "nosniff");
    headers.emplace("Cache-Control", "no-store");
    response->write(code, proxied.body, headers);
  }

  /**
   * @brief Forward a panel request on its own thread and pass a server-sent event stream on as it arrives.
   *
   * A `text/event-stream` response with status 200 is relayed piece by piece and the connection closes when it
   * ends. Any other response is collected and sent as `proxyPluginRequest()` would.
   *
   * @param response The HTTP response object, kept alive by the thread.
   * @param request The HTTP request object.
   * @param id Plugin ID.
   * @param path Path and query to request.
   */
  void stream_plugin_request(const resp_https_t &response, const req_https_t &request, const std::string &id, const std::string &path) {
    std::thread([response, request, id, path]() {
      auto gone = std::make_shared<std::atomic<bool>>(false);  // the browser went away
      const auto on_sent = [gone](const SimpleWeb::error_code &ec) {
        if (ec) {
          *gone = true;
        }
      };
      bool streaming = false;
      plugins::proxy_response_t collected;
      constexpr std::size_t max_collected = 4 * 1024 * 1024;

      const plugins::proxy_head_t on_head = [&](int status, const std::string &content_type) {
        collected.status = status;
        collected.content_type = content_type;
        streaming = status == 200 && content_type.starts_with("text/event-stream");
        if (streaming) {
          SimpleWeb::CaseInsensitiveMultimap headers;
          headers.emplace("Content-Type", "text/event-stream");
          headers.emplace("Cache-Control", "no-store");
          headers.emplace("Connection", "close");
          headers.emplace("X-Frame-Options", "DENY");
          headers.emplace("Content-Security-Policy", "frame-ancestors 'none'; sandbox;");
          headers.emplace("X-Content-Type-Options", "nosniff");
          response->close_connection_after_response = true;
          response->write(SimpleWeb::StatusCode::success_ok, headers);
          response->send(on_sent);
        }
      };
      const plugins::proxy_data_t on_data = [&](std::string_view data) {
        if (*gone) {
          return false;
        }
        if (!streaming) {
          if (collected.body.size() + data.size() > max_collected) {
            return false;
          }
          collected.body.append(data);
          return true;
        }
        response->write(data.data(), static_cast<std::streamsize>(data.size()));
        response->send(on_sent);
        return true;
      };

      std::string error;
      const auto result = plugins::proxy_stream(id, path, on_head, on_data, plugin_stream_duration, error);
      if (!streaming) {
        write_proxied_response(response, request, result, collected, error);
      }
    }).detach();
  }

  /**
   * @brief Forward a GET request from a plugin panel to the local port the plugin declares.
   *
   * Lets a panel read the state of a local service the plugin started without leaving Sunshine's origin.
   * Only GET is forwarded, only to 127.0.0.1, and only to the port in the plugin's manifest. With
   * `stream=1`, a server-sent event stream (`text/event-stream`) is passed on as it arrives, for up to
   * four minutes; an `EventSource` reconnects on its own when it ends.
   *
   * @api_examples{/api/plugins/proxy?id=stadia-controller&path=/_input| GET| null}
   * @api_examples{/api/plugins/proxy?id=stadia-controller&path=/_events&stream=1| GET| null}
   */
  void proxyPluginRequest(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    const auto query_params = request->parse_query_string();
    const auto id_it = query_params.find("id");
    const auto path_it = query_params.find("path");
    if (id_it == query_params.end() || path_it == query_params.end()) {
      bad_request(response, request, "Plugin id and path are required");
      return;
    }

    if (const auto stream_it = query_params.find("stream"); stream_it != query_params.end() && stream_it->second == "1") {
      stream_plugin_request(response, request, id_it->second, path_it->second);
      return;
    }

    plugins::proxy_response_t proxied;
    std::string error;
    const auto result = plugins::proxy_get(id_it->second, path_it->second, proxied, error);
    write_proxied_response(response, request, result, proxied, error);
  }

  /**
   * @brief Rescan the plugin directories to pick up added or removed custom plugins.
   *
   * @api_examples{/api/plugins/rescan| POST| null}
   */
  void rescanPlugins(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    plugins::rescan();
    proc::refresh(config::stream.file_apps);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["plugins"] = plugins::list();
    send_response(response, output_tree);
  }

  /**
   * @brief Copy a plugin's folder on this host, or download one from its update feed, into the custom plugins
   * directory, adding or replacing the plugin.
   * The body for the post request should be JSON serialized in one of the following formats:
   * @code{.json}
   * {
   *   "path": "C:\\Users\\me\\Documents\\SunshinePlugins\\my-plugin"
   * }
   * @endcode
   * @code{.json}
   * {
   *   "url": "https://github.com/me/my-plugin"
   * }
   * @endcode
   * A URL is an update feed, or a GitHub repository whose latest release has a `latest.json` feed; see
   * `plugins::import_url()`.
   *
   * @api_examples{/api/plugins/import| POST| {"path":"C:\\Users\\me\\Documents\\SunshinePlugins\\my-plugin"}}
   */
  void importPlugin(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nlohmann::json body;
    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      body = nlohmann::json::parse(ss);
    } catch (const nlohmann::json::exception &) {
      bad_request(response, request, "Invalid plugin request");
      return;
    }
    const auto non_empty_string = [&body](const char *key) {
      return body.is_object() && body.contains(key) && body[key].is_string() && !body[key].get<std::string>().empty();
    };
    const bool from_url = non_empty_string("url");
    if (!from_url && !non_empty_string("path")) {
      bad_request(response, request, "Plugin folder or URL is required");
      return;
    }

    std::string id;
    bool updated = false;
    std::string error;
    plugins::result_e result;
    if (from_url) {
      result = plugins::import_url(body["url"].get<std::string>(), id, updated, error);
    } else {
      const auto path = body["path"].get<std::string>();
      result = plugins::import_folder(fs::path {std::u8string {path.begin(), path.end()}}, id, updated, error);
    }
    if (result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    proc::refresh(config::stream.file_apps);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["id"] = id;
    output_tree["updated"] = updated;
    send_response(response, output_tree);
  }

  /**
   * @brief Read the catalog of bundled plugins and the update feed of every custom plugin imported from a URL, and
   * return the plugins.
   *
   * Each plugin that was checked has `update`, with the latest `version` or the `error` that stopped the feed being
   * read, and `needs_newer_sunshine` when that version doesn't work in this Sunshine. `update_available` is `true` when
   * the plugin can be updated with `/api/plugins/update`. The response also has `checked`, `available` and `failed`
   * counts, and `catalog_error` when the catalog couldn't be read.
   *
   * @api_examples{/api/plugins/check-updates| POST| null}
   */
  void checkPluginUpdates(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    // On its own thread: the web UI checks as its page loads, and a slow network mustn't hold up the rest of the page
    std::thread([response]() {
      const auto summary = plugins::check_for_updates();

      nlohmann::json output_tree;
      output_tree["status"] = true;
      output_tree["checked"] = summary.checked;
      output_tree["available"] = summary.available;
      output_tree["failed"] = summary.failed;
      output_tree["catalog_error"] = summary.catalog_error;
      output_tree["plugins"] = plugins::list();
      send_response(response, output_tree);
    }).detach();
  }

  /**
   * @brief Download the latest version of a plugin: a bundled one's from the plugin catalog, or a custom one's from the
   * update feed it was imported from.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "id": "my-plugin"
   * }
   * @endcode
   * An installed plugin whose version changed then needs a reinstall with `/api/plugins/install`.
   *
   * @api_examples{/api/plugins/update| POST| {"id":"my-plugin"}}
   */
  void updatePlugin(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nlohmann::json body;
    const auto id = read_plugin_request(response, request, body);
    if (!id) {
      return;
    }

    std::string error;
    if (const auto result = plugins::update(*id, error); result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    proc::refresh(config::stream.file_apps);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["id"] = *id;
    send_response(response, output_tree);
  }

  /**
   * @brief Remove the downloaded update of a bundled plugin, going back to the version that ships with Sunshine.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "id": "steam"
   * }
   * @endcode
   * An installed plugin whose version changed then needs a reinstall with `/api/plugins/install`.
   *
   * @api_examples{/api/plugins/use-bundled| POST| {"id":"steam"}}
   */
  void useBundledPlugin(const resp_https_t &response, const req_https_t &request) {
    if (!check_content_type(response, request, "application/json")) {
      return;
    }
    if (!authenticate(response, request)) {
      return;
    }

    std::string client_id = get_client_id(request);
    if (!validate_csrf_token(response, request, client_id)) {
      return;
    }

    print_req(request);

    nlohmann::json body;
    const auto id = read_plugin_request(response, request, body);
    if (!id) {
      return;
    }

    std::string error;
    if (const auto result = plugins::use_bundled(*id, error); result != plugins::result_e::ok) {
      send_plugin_error(response, request, result, error);
      return;
    }

    proc::refresh(config::stream.file_apps);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["id"] = *id;
    send_response(response, output_tree);
  }

  void getCaCertificate(const resp_https_t &response, const req_https_t &request) {
    const auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    if (net::from_address(address) > http::origin_web_ui_allowed) {
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return;
    }
    const auto pem = webui_cert::status().ca_pem;
    if (pem.empty()) {
      not_found(response, request);
      return;
    }
    response->write(pem, {{"Content-Type", "application/x-x509-ca-cert"}});
  }

  void sync_certificate_trust() {
    if (!webui_cert::trust_supported()) {
      return;
    }
    const auto ca_pem = webui_cert::status().ca_pem;
    if (!config::sunshine.webui_trust_ca || ca_pem.empty()) {
      if (!webui_cert::untrust()) {
        BOOST_LOG(warning) << "Web UI: couldn't remove Sunshine's certificate authority from this computer's trusted certificates"sv;
      }
      return;
    }
    const bool was_trusted = webui_cert::trusted(ca_pem);
    if (!webui_cert::trust(ca_pem)) {
      BOOST_LOG(warning) << "Web UI: couldn't add the certificate authority to this computer's trusted certificates, which needs Sunshine to run as a service or as administrator"sv;
    } else if (!was_trusted) {
      BOOST_LOG(info) << "Web UI: added the certificate authority to this computer's trusted certificates"sv;
    }
  }

  namespace {
    /**
     * @brief Describe the Web UI's certificate and how devices can come to trust it.
     *
     * @return The description, as `GET /api/certificate` returns it.
     */
    nlohmann::json describe_certificate() {
      const auto status = webui_cert::status();
      nlohmann::json output_tree;
      output_tree["status"] = true;
      output_tree["generated"] = !status.ca_pem.empty();
      output_tree["trust_supported"] = webui_cert::trust_supported();
      output_tree["trust_enabled"] = config::sunshine.webui_trust_ca;
      output_tree["trusted_here"] = !status.ca_pem.empty() && webui_cert::trusted(status.ca_pem);
      if (!status.ca_pem.empty()) {
        // Show addresses other devices can use
        auto identity = status.identity;
        std::erase(identity.dns, "localhost");
        std::erase(identity.addresses, "127.0.0.1");
        std::erase(identity.addresses, "::1");
        output_tree["ca_fingerprint"] = webui_cert::fingerprint(status.ca_pem);
        output_tree["urls"] = webui_cert::origins(identity, net::map_port(PORT_HTTPS));
        const auto host = identity.dns.empty() ? "localhost"s : identity.dns.back();
        output_tree["download_url"] = std::format("http://{}:{}/ca.crt", host, net::map_port(nvhttp::PORT_HTTP));
      }
      return output_tree;
    }
  }  // namespace

  /**
   * @brief Describe the Web UI's certificate and how devices can come to trust it.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/certificate| GET| null}
   */
  void getCertificate(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request)) {
      return;
    }
    print_req(request);
    send_response(response, describe_certificate());
  }

  /**
   * @brief Choose whether this computer trusts the generated certificate authority, and save the choice as
   * `webui_trust_ca`. Takes effect right away.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "trust": true
   * }
   * @endcode
   * The response is the same as `GET /api/certificate`'s.
   *
   * @api_examples{/api/certificate/trust| POST| {"trust":true}}
   */
  void setCertificateTrust(const resp_https_t &response, const req_https_t &request) {
    if (!authenticate(response, request) || !validate_csrf_token(response, request, get_client_id(request)) || !check_content_type(response, request, "application/json")) {
      return;
    }
    print_req(request);

    bool trust = false;
    try {
      trust = nlohmann::json::parse(request->content.string()).at("trust").get<bool>();
    } catch (const std::exception &e) {
      bad_request(response, request, e.what());
      return;
    }

    const auto content = file_handler::read_file(config::sunshine.config_file.c_str());
    if (file_handler::write_file(config::sunshine.config_file.c_str(), config::set_option(content, "webui_trust_ca", trust ? "enabled" : "disabled")) != 0) {
      bad_request(response, request, "Couldn't save the configuration");
      return;
    }
    config::sunshine.webui_trust_ca = trust;
    sync_certificate_trust();
    send_response(response, describe_certificate());
  }

  namespace {
    /**
     * @brief Web UI server that can switch to a renewed certificate while running.
     */
    class webui_server_t: public https_server_t {
    public:
      using https_server_t::https_server_t;

      /**
       * @brief Use new certificate files for connections from now on. Call on the server's thread once it runs.
       *
       * @param cert Certificate file.
       * @param pkey Private key file.
       */
      void reload(const std::string &cert, const std::string &pkey) {
        context.use_certificate_chain_file(cert);
        context.use_private_key_file(pkey, boost::asio::ssl::context::pem);
      }
    };

    /**
     * @brief Bring the generated certificate up to date with this host's names and addresses.
     *
     * @param files The certificate files.
     * @return What was done.
     */
    webui_cert::result_e refresh_certificate(const webui_cert::files_t &files) {
      const auto identity = webui_cert::host_identity();
      const auto result = webui_cert::ensure(files, identity);
      if (result == webui_cert::result_e::failed) {
        return result;
      }

      webui_cert::set_status({file_handler::read_file(files.ca_cert.string().c_str()), identity});
      if (result == webui_cert::result_e::new_authority) {
        BOOST_LOG(info) << "Web UI: made a certificate authority. Install it on your devices from the Troubleshooting page to avoid browser warnings"sv;
      } else if (result == webui_cert::result_e::issued) {
        BOOST_LOG(info) << "Web UI: issued a new certificate"sv;
      }
      return result;
    }
  }  // namespace

  /**
   * @brief Start the HTTPS configuration server.
   */
  void start() {
    platf::set_thread_name("confighttp");
    const auto shutdown_event = mail::man->event<bool>(mail::shutdown);

    const auto port_https = net::map_port(PORT_HTTPS);
    const auto address_family = net::af_from_enum_string(config::sunshine.address_family);

    // The Web UI has its own certificate, because Moonlight clients pin the pairing one and could not follow a renewal
    std::string cert = config::sunshine.webui_cert;
    std::string pkey = config::sunshine.webui_pkey;
    const auto generated = webui_cert::files_in(fs::path {config::nvhttp.pkey}.parent_path());
    bool managed = false;
    if ((!cert.empty() || !pkey.empty()) && !webui_cert::usable(cert, pkey)) {
      BOOST_LOG(error) << "Web UI: webui_cert and webui_pkey aren't a readable certificate and its private key, so a generated certificate is used"sv;
      cert.clear();
    }
    if (cert.empty()) {
      managed = refresh_certificate(generated) != webui_cert::result_e::failed;
      cert = managed ? generated.cert.string() : config::nvhttp.cert;
      pkey = managed ? generated.pkey.string() : config::nvhttp.pkey;
    }
    sync_certificate_trust();

    webui_server_t server {cert, pkey};

    // The host's addresses can change while Sunshine runs, and the certificate can come up for renewal
    std::unique_ptr<boost::asio::steady_timer> refresh_timer;
    std::function<void()> schedule_refresh = [&]() {
      refresh_timer->expires_after(5min);
      refresh_timer->async_wait([&](const boost::system::error_code &ec) {
        if (ec) {
          return;
        }
        try {
          const auto result = refresh_certificate(generated);
          if (result == webui_cert::result_e::issued || result == webui_cert::result_e::new_authority) {
            server.reload(cert, pkey);
          }
          if (result == webui_cert::result_e::new_authority) {
            sync_certificate_trust();
          }
        } catch (const std::exception &e) {
          BOOST_LOG(warning) << "Web UI: couldn't refresh the certificate: "sv << e.what();
        }
        schedule_refresh();
      });
    };

    // Helper to create page handler lambdas without repeating the signature
    auto page_handler = [](const char *file, bool require_auth = true, bool redirect_if_username = false) {
      return [file, require_auth, redirect_if_username](const resp_https_t &response, const req_https_t &request) {
        getPage(response, request, file, require_auth, redirect_if_username);
      };
    };

    // Default resource handlers
    const https_handler_t bad_request_handler = [](const resp_https_t &response, const req_https_t &request) {
      bad_request(response, request);
    };
    const https_handler_t not_found_handler = [](const resp_https_t &response, const req_https_t &request) {
      not_found(response, request);
    };

    // error by default
    server.default_resource["DELETE"] = bad_request_handler;
    server.default_resource["PATCH"] = bad_request_handler;
    server.default_resource["POST"] = bad_request_handler;
    server.default_resource["PUT"] = bad_request_handler;
    server.default_resource["GET"] = not_found_handler;

    // web pages
    server.resource["^/$"]["GET"] = page_handler("index.html");
    server.resource["^/apps/?$"]["GET"] = page_handler("apps.html");
    server.resource["^/client-commands/?$"]["GET"] = page_handler("client-commands.html");
    server.resource["^/clients/?$"]["GET"] = page_handler("clients.html");
    server.resource["^/config/?$"]["GET"] = page_handler("config.html");
    server.resource["^/featured/?$"]["GET"] = page_handler("featured.html");
    server.resource["^/login/?$"]["GET"] = getLoginPage;
    server.resource["^/logout/?$"]["GET"] = page_handler("logout.html", false);
    server.resource["^/password/?$"]["GET"] = page_handler("password.html");
    server.resource["^/pin/?$"]["GET"] = page_handler("pin.html");
    server.resource["^/plugins/?$"]["GET"] = page_handler("plugins.html");
    server.resource["^/troubleshooting/?$"]["GET"] = page_handler("troubleshooting.html");
    server.resource["^/welcome/?$"]["GET"] = page_handler("welcome.html", false, true);

    // rest api
    server.resource["^/api/browse$"]["GET"] = browseDirectory;
    server.resource["^/api/apps$"]["GET"] = getApps;
    server.resource["^/api/apps$"]["POST"] = saveApp;
    server.resource["^/api/apps/([0-9]+)$"]["DELETE"] = deleteApp;
    server.resource["^/api/apps/close$"]["POST"] = closeApp;
    server.resource["^/api/apps/plugins$"]["POST"] = saveAppPlugins;
    server.resource["^/api/client-commands$"]["GET"] = getClientCommands;
    server.resource["^/api/client-commands$"]["POST"] = saveClientCommands;
    server.resource["^/api/clients/list$"]["GET"] = getClients;
    server.resource["^/api/clients/unpair$"]["POST"] = unpair;
    server.resource["^/api/clients/unpair-all$"]["POST"] = unpairAll;
    server.resource["^/api/clients/update$"]["POST"] = updateClient;
    server.resource["^/api/clients/plugin-options$"]["GET"] = getClientPluginOptions;
    server.resource["^/api/clients/plugin-options$"]["POST"] = saveClientPluginOptions;
    server.resource["^/api/config$"]["GET"] = getConfig;
    server.resource["^/api/config$"]["POST"] = saveConfig;
    server.resource["^/api/configLocale$"]["GET"] = getLocale;
    server.resource["^/api/health$"]["GET"] = getHealth;
    server.resource["^/ca\\.crt$"]["GET"] = getCaCertificate;
    server.resource["^/api/certificate$"]["GET"] = getCertificate;
    server.resource["^/api/certificate/trust$"]["POST"] = setCertificateTrust;
    server.resource["^/api/login$"]["POST"] = login;
    server.resource["^/api/logout$"]["POST"] = logout;
    server.resource["^/api/covers/([0-9]+)$"]["GET"] = getCover;
    server.resource["^/api/covers/upload$"]["POST"] = uploadCover;
    server.resource["^/api/csrf-token$"]["GET"] = getCSRFToken;
    server.resource["^/api/password$"]["POST"] = savePassword;
    server.resource["^/api/pin$"]["DELETE"] = cancelPairing;
    server.resource["^/api/pin$"]["GET"] = getPendingPairings;
    server.resource["^/api/pin$"]["POST"] = savePin;
    server.resource["^/api/plugins$"]["GET"] = getPlugins;
    server.resource["^/api/plugins/config$"]["POST"] = savePluginConfig;
    server.resource["^/api/plugins/install$"]["POST"] = installPlugin;
    server.resource["^/api/plugins/action$"]["POST"] = runPluginAction;
    server.resource["^/api/plugins/import$"]["POST"] = importPlugin;
    server.resource["^/api/plugins/check-updates$"]["POST"] = checkPluginUpdates;
    server.resource["^/api/plugins/update$"]["POST"] = updatePlugin;
    server.resource["^/api/plugins/use-bundled$"]["POST"] = useBundledPlugin;
    server.resource["^/api/plugins/guide$"]["GET"] = getPluginGuide;
    server.resource["^/api/plugins/log$"]["GET"] = getPluginLog;
    server.resource["^/api/plugins/choices$"]["GET"] = getPluginChoices;
    server.resource["^/api/plugins/status$"]["GET"] = getPluginStatus;
    server.resource["^/api/plugins/notices$"]["GET"] = getPluginNotices;
    server.resource["^/api/plugins/panel$"]["GET"] = getPluginPanel;
    server.resource["^/api/plugins/proxy$"]["GET"] = proxyPluginRequest;
    server.resource["^/api/plugins/rescan$"]["POST"] = rescanPlugins;
    server.resource["^/api/plugins/uninstall$"]["POST"] = uninstallPlugin;
    server.resource["^/api/logs$"]["GET"] = getLogs;
    server.resource["^/api/traces$"]["GET"] = getTraces;
    server.resource["^/api/traces/([A-Za-z0-9_-]+)/zip$"]["GET"] = getTraceZip;
    server.resource["^/api/traces/([A-Za-z0-9_-]+)/files/([A-Za-z0-9._/-]+)$"]["GET"] = getTraceFile;
    server.resource["^/api/traces/([A-Za-z0-9_-]+)$"]["DELETE"] = deleteTrace;
    server.resource["^/api/traces/([A-Za-z0-9_-]+)/plugins$"]["POST"] = rerunTracePlugins;
    server.resource["^/api/reset-display-device-persistence$"]["POST"] = resetDisplayDevicePersistence;
    server.resource["^/api/restore-displays$"]["GET"] = restoreDisplays;
    server.resource["^/api/restore-displays$"]["POST"] = restoreDisplays;
    server.resource["^/api/reset-portal-token$"]["POST"] = resetPortalToken;
    server.resource["^/api/restart$"]["POST"] = restart;

    // static/dynamic resources
    server.resource["^/images/sunshine.ico$"]["GET"] = getFaviconImage;
    server.resource["^/images/logo-sunshine-45.png$"]["GET"] = getSunshineLogoImage;
    server.resource["^/assets\\/.+$"]["GET"] = getAsset;

    server.config.reuse_address = true;
    server.config.address = net::get_bind_address(address_family);
    server.config.port = port_https;

    const auto display_addr = net::get_bind_address_url_host();

    auto accept_and_run = [&](auto *server) {
      try {
        platf::set_thread_name("confighttp::tcp");
        server->start([&](const unsigned short port) {
          BOOST_LOG(info) << "Configuration UI available at [https://"sv << display_addr << ":" << port << "]";
          if (managed) {
            refresh_timer = std::make_unique<boost::asio::steady_timer>(*server->io_service);
            schedule_refresh();
          }
        });
      } catch (boost::system::system_error &err) {
        // It's possible the exception gets thrown after calling server->stop() from a different thread
        if (shutdown_event->peek()) {
          return;
        }

        BOOST_LOG(fatal) << "Couldn't start Configuration HTTPS server on port ["sv << port_https << "]: "sv << err.what();
        shutdown_event->raise(true);
        return;
      }
    };
    std::jthread tcp {accept_and_run, &server};

    // Wait for any event
    shutdown_event->view();

    server.stop();

    tcp.join();
  }
}  // namespace confighttp
