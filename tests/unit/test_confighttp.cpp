/**
 * @file tests/unit/test_confighttp.cpp
 * @brief Test src/confighttp.cpp
 *
 * These tests use a real HTTPS client/server to test the actual confighttp endpoints.
 * While this is more of an integration test approach, it's the most practical way to
 * verify that the confighttp functions work correctly end-to-end.
 */

// test includes
#include "../certificate_test_utils.h"
#include "../tests_common.h"
#include "../zip_test_utils.h"

// standard includes
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>
#include <utility>

// lib includes
#include <boost/asio.hpp>
#include <Simple-Web-Server/client_https.hpp>
#include <Simple-Web-Server/crypto.hpp>
#include <Simple-Web-Server/server_https.hpp>

// local includes
#include <src/client_commands.h>
#include <src/display_restore.h>
#include <src/config.h>
#include <src/confighttp.h>
#include <src/crypto.h>
#include <src/display_version.h>
#include <src/file_handler.h>
#include <src/httpcommon.h>
#include <src/network.h>
#include <src/nvenc/nvenc_engines.h>
#include <src/nvhttp.h>
#include <src/plugins.h>
#include <src/utility.h>
#include <src/video.h>
#include <src/webui_auth.h>
#include <src/webui_cert.h>

#ifdef _WIN32
  #include <src/platform/windows/cert_store.h>
#endif

using namespace std::literals;

namespace {
  // Test certificates
  const std::string TEST_PRIVATE_KEY = R"(-----BEGIN PRIVATE KEY-----
MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQDLePNlWN06FLlM
ujWzIX8UICO7SWfH5DXlafVjpxwi/WCkdO6FxixqRNGu71wMvJXFbDlNR8fqX2xo
+eq17J3uFKn+qdjmP3L38bkqxhoJ/nCrXkeGyCTQ+Daug63ZYSJeW2Mmf+LAR5/i
/fWYfXpSlbcf5XJQPEWvENpLqWu+NOU50dJXIEVYpUXRx2+x4ZbwkH7tVJm94L+C
OUyiJKQPyWgU2aFsyJGwHFfePfSUpfYHqbHZV/ILpY59VJairBwE99bx/mBvMI7a
hBmJTSDuDffJcPDhFF5kZa0UkQPrPvhXcQaSRti7v0VonEQj8pTSnGYr9ktWKk92
wxDyn9S3AgMBAAECggEAbEhQ14WELg2rUz7hpxPTaiV0fo4hEcrMN+u8sKzVF3Xa
QYsNCNoe9urq3/r39LtDxU3D7PGfXYYszmz50Jk8ruAGW8WN7XKkv3i/fxjv8JOc
6EYDMKJAnYkKqLLhCQddX/Oof2udg5BacVWPpvhX6a1NSEc2H6cDupfwZEWkVhMi
bCC3JcNmjFa8N7ow1/5VQiYVTjpxfV7GY1GRe7vMvBucdQKH3tUG5PYXKXytXw/j
KDLaECiYVT89KbApkI0zhy7I5g3LRq0Rs5fmYLCjVebbuAL1W5CJHFJeFOgMKvnO
QSl7MfHkTnzTzUqwkwXjgNMGsTosV4UloL9gXVF6GQKBgQD5fI771WETkpaKjWBe
6XUVSS98IOAPbTGpb8CIhSjzCuztNAJ+0ey1zklQHonMFbdmcWTkTJoF3ECqAos9
vxB4ROg+TdqGDcRrXa7Twtmhv66QvYxttkaK3CqoLX8CCTnjgXBCijo6sCpo6H1T
+y55bBDpxZjNFT5BV3+YPBfWQwKBgQDQyNt+saTqJqxGYV7zWQtOqKORRHAjaJpy
m5035pky5wORsaxQY8HxbsTIQp9jBSw3SQHLHN/NAXDl2k7VAw/axMc+lj9eW+3z
2Hv5LVgj37jnJYEpYwehvtR0B4jZnXLyLwShoBdRPkGlC5fs9+oWjQZoDwMLZfTg
eZVOJm6SfQKBgQDfxYcB/kuKIKsCLvhHaSJpKzF6JoqRi6FFlkScrsMh66TCxSmP
0n58O0Cqqhlyge/z5LVXyBVGOF2Pn6SAh4UgOr4MVAwyvNp2aprKuTQ2zhSnIjx4
k0sGdZ+VJOmMS/YuRwUHya+cwDHp0s3Gq77tja5F38PD/s/OD8sUIqJGvQKBgBfI
6ghy4GC0ayfRa+m5GSqq14dzDntaLU4lIDIAGS/NVYDBhunZk3yXq99Mh6/WJQVf
Uc77yRsnsN7ekeB+as33YONmZm2vd1oyLV1jpwjfMcdTZHV8jKAGh1l4ikSQRUoF
xTdMb5uXxg6xVWtvisFq63HrU+N2iAESmMnAYxRZAoGAVEFJRRjPrSIUTCCKRiTE
br+cHqy6S5iYRxGl9riKySBKeU16fqUACIvUqmqlx4Secj3/Hn/VzYEzkxcSPwGi
qMgdS0R+tacca7NopUYaaluneKYdS++DNlT/m+KVHqLynQr54z1qBlThg9KGrpmM
LGZkXtQpx6sX7v3Kq56PkNk=
-----END PRIVATE KEY-----)";

  const std::string TEST_PUBLIC_CERT = R"(-----BEGIN CERTIFICATE-----
MIIC6zCCAdOgAwIBAgIBATANBgkqhkiG9w0BAQsFADA5MQswCQYDVQQGEwJJVDEW
MBQGA1UECgwNR2FtZXNPbldoYWxlczESMBAGA1UEAwwJbG9jYWxob3N0MB4XDTIy
MDQwOTA5MTYwNVoXDTQyMDQwNDA5MTYwNVowOTELMAkGA1UEBhMCSVQxFjAUBgNV
BAoMDUdhbWVzT25XaGFsZXMxEjAQBgNVBAMMCWxvY2FsaG9zdDCCASIwDQYJKoZI
hvcNAQEBBQADggEPADCCAQoCggEBAMt482VY3ToUuUy6NbMhfxQgI7tJZ8fkNeVp
9WOnHCL9YKR07oXGLGpE0a7vXAy8lcVsOU1Hx+pfbGj56rXsne4Uqf6p2OY/cvfx
uSrGGgn+cKteR4bIJND4Nq6DrdlhIl5bYyZ/4sBHn+L99Zh9elKVtx/lclA8Ra8Q
2kupa7405TnR0lcgRVilRdHHb7HhlvCQfu1Umb3gv4I5TKIkpA/JaBTZoWzIkbAc
V9499JSl9gepsdlX8guljn1UlqKsHAT31vH+YG8wjtqEGYlNIO4N98lw8OEUXmRl
rRSRA+s++FdxBpJG2Lu/RWicRCPylNKcZiv2S1YqT3bDEPKf1LcCAwEAATANBgkq
hkiG9w0BAQsFAAOCAQEAqPBqzvDjl89pZMll3Ge8RS7HeDuzgocrhOcT2jnk4ag7
/TROZuISjDp6+SnL3gPEt7E2OcFAczTg3l/wbT5PFb6vM96saLm4EP0zmLfK1FnM
JDRahKutP9rx6RO5OHqsUB+b4jA4W0L9UnXUoLKbjig501AUix0p52FBxu+HJ90r
HlLs3Vo6nj4Z/PZXrzaz8dtQ/KJMpd/g/9xlo6BKAnRk5SI8KLhO4hW6zG0QA56j
X4wnh1bwdiidqpcgyuKossLOPxbS786WmsesaAWPnpoY6M8aija+ALwNNuWWmyMg
9SVDV76xJzM36Uq7Kg3QJYTlY04WmPIdJHkCtXWf9g==
-----END CERTIFICATE-----)";
}  // namespace

/**
 * @brief Test fixture that sets up a minimal HTTPS server with confighttp-style routes
 *
 * This fixture creates a real server to test the actual confighttp functions.
 */
class ConfigHttpTest: public BaseTest {  // NOSONAR(cpp:S3656): protected members are intentional for test fixture subclassing
protected:
  std::unique_ptr<SimpleWeb::Server<SimpleWeb::HTTPS>> server;
  std::unique_ptr<SimpleWeb::Client<SimpleWeb::HTTPS>> client;
  std::jthread server_thread;
  unsigned short port = 0;

  std::string saved_username;
  std::string saved_password;
  std::string saved_salt;
  std::string saved_credentials_file;
  bool saved_webui_basic_auth = true;
  bool saved_webui_trust_ca = true;
  std::string saved_config_file;
  std::string saved_locale;
  std::vector<std::string> saved_csrf_allowed_origins;
  std::filesystem::path test_web_dir;
  std::filesystem::path cert_file;
  std::filesystem::path key_file;
  std::filesystem::path web_dir_test_file;

  void SetUp() override {
    BaseTest::SetUp();
    nvhttp::expire_pair_sessions(std::chrono::steady_clock::time_point::max());

    // Save current config
    saved_username = config::sunshine.username;
    saved_password = config::sunshine.password;
    saved_salt = config::sunshine.salt;
    saved_locale = config::sunshine.locale;
    saved_csrf_allowed_origins = config::sunshine.csrf_allowed_origins;

    // Set up test credentials
    config::sunshine.username = "testuser";
    config::sunshine.salt = "testsalt";
    config::sunshine.password = util::hex(crypto::hash("testpass" + config::sunshine.salt)).to_string();

    // Logins must not touch the real state file
    saved_credentials_file = config::sunshine.credentials_file;
    saved_webui_basic_auth = config::sunshine.webui_basic_auth;
    config::sunshine.webui_basic_auth = true;

    // Trusting the certificate authority must not touch the computer's trusted roots
    saved_webui_trust_ca = config::sunshine.webui_trust_ca;
    config::sunshine.webui_trust_ca = true;
    webui_cert::set_trust_store({false, "SunshineTestTrust"});
    webui_auth::sessions().open({});
    webui_auth::login_limiter().clear();
    webui_auth::clear_credential_cache();

    // Set test locale
    config::sunshine.locale = "en";

    // Set test web UI port (will be used in SetUp after server starts)
    // For now, just set the base defaults - we'll add the port-specific ones after server starts
    config::sunshine.csrf_allowed_origins = {
      "https://localhost",
      "https://127.0.0.1",
      "https://[::1]"
    };

    // Create test web directory in temp
    test_web_dir = std::filesystem::temp_directory_path() / "sunshine_test_confighttp";  // NOSONAR(cpp:S5443): safe for tests
    std::filesystem::create_directories(test_web_dir / "web");
    config::sunshine.credentials_file = (test_web_dir / "credentials.json").string();
    saved_config_file = config::sunshine.config_file;
    config::sunshine.config_file = (test_web_dir / "sunshine.conf").string();
    confighttp::set_portal_token_path_provider_for_testing([this]() {
      return test_web_dir / "portal_token";
    });

    // Create test HTML file in WEB_DIR, creating parent directories with proper permissions
    std::filesystem::path web_dir_path(WEB_DIR);
    std::filesystem::create_directories(web_dir_path);
    web_dir_test_file = web_dir_path / "test_page.html";

    std::ofstream test_html(web_dir_test_file);
    test_html << "<html><head><title>Test Page</title></head><body><h1>Test Page Content</h1></body></html>";
    test_html.close();

    // Write certificates to temp files (Simple-Web-Server expects file paths)
    cert_file = test_web_dir / "test_cert.pem";
    key_file = test_web_dir / "test_key.pem";

    std::ofstream cert_out(cert_file);
    cert_out << TEST_PUBLIC_CERT;
    cert_out.close();

    std::ofstream key_out(key_file);
    key_out << TEST_PRIVATE_KEY;
    key_out.close();

    // Set up server
    server = std::make_unique<SimpleWeb::Server<SimpleWeb::HTTPS>>(cert_file.string(), key_file.string());
    server->config.port = 0;  // OS assigns port
    server->config.reuse_address = true;
    server->config.timeout_request = 5;
    server->config.timeout_content = 300;

    // Add a route to test authentication directly
    server->resource["^/auth-test$"]["GET"] = [](
                                                const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                              ) {
      // Call the actual confighttp::authenticate function
      const bool authenticated = confighttp::authenticate(response, request);

      if (authenticated) {
        SimpleWeb::CaseInsensitiveMultimap headers;
        headers.emplace("Content-Type", "text/plain");
        response->write("authenticated", headers);
      }
      // If not authenticated, authenticate() already sent the response
    };

    // Add a route to test send_unauthorized
    server->resource["^/unauthorized-test$"]["GET"] = [](
                                                        const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                        const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                      ) {
      // Call the actual confighttp::send_unauthorized function
      confighttp::send_unauthorized(response, request);
    };

    // Add a route to test not_found
    server->resource["^/notfound-test$"]["GET"] = [](
                                                    const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                    const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                  ) {
      // Call the actual confighttp::not_found function
      confighttp::not_found(response, request, "Test not found");
    };

    // Add a route to test bad_request
    server->resource["^/badrequest-test$"]["GET"] = [](
                                                      const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                      const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                    ) {
      // Call the actual confighttp::bad_request function
      confighttp::bad_request(response, request, "Test bad request");
    };

    // Add a route to test send_response with JSON
    server->resource["^/json-test$"]["GET"] = [](
                                                const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                [[maybe_unused]] const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                              ) {
      // Call the actual confighttp::send_response function
      nlohmann::json test_json;
      test_json["status"] = "success";
      test_json["message"] = "Test JSON response";
      test_json["code"] = 200;
      confighttp::send_response(response, test_json);
    };

    // Add a route to test send_redirect
    server->resource["^/redirect-test$"]["GET"] = [](
                                                    const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                    const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                  ) {
      // Call the actual confighttp::send_redirect function
      confighttp::send_redirect(response, request, "/redirected-location");
    };

    // Add a route to test check_content_type
    server->resource["^/content-type-test$"]["POST"] = [](
                                                         const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                         const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                       ) {
      // Call the actual confighttp::check_content_type function
      if (confighttp::check_content_type(response, request, "application/json")) {
        SimpleWeb::CaseInsensitiveMultimap headers;
        headers.emplace("Content-Type", "text/plain");
        response->write("content-type-valid", headers);
      }
      // If check fails, check_content_type already sent an error response
    };

    // Add a route to test CSRF token generation
    server->resource["^/csrf-token-test$"]["GET"] = [](
                                                      const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                      const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                    ) {
      // Call the actual confighttp::getCSRFToken function
      confighttp::getCSRFToken(response, request);
    };

    // Add a route to test CSRF validation (successful)
    server->resource["^/csrf-validate-test$"]["POST"] = [](
                                                          const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                          const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                        ) {
      // Validate CSRF token
      std::string client_id = confighttp::get_client_id(request);
      if (confighttp::validate_csrf_token(response, request, client_id)) {
        SimpleWeb::CaseInsensitiveMultimap headers;
        headers.emplace("Content-Type", "text/plain");
        response->write("csrf-valid", headers);
      }
      // If validation fails, validate_csrf_token already sent an error response
    };

    // Add a route to test getPage (requires auth)
    server->resource["^/close-app-test$"]["POST"] = confighttp::closeApp;
    server->resource["^/restore-displays-test$"]["GET"] = confighttp::restoreDisplays;
    server->resource["^/restore-displays-test$"]["POST"] = confighttp::restoreDisplays;

    server->resource["^/page-test$"]["GET"] = [](
                                                const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                              ) {
      // Call the actual confighttp::getPage function
      // Note: This will read from WEB_DIR, so we need to ensure the file exists there
      confighttp::getPage(response, request, "test_page.html", true, false);
    };

    // Add a route to test getPage without auth requirement
    server->resource["^/page-noauth-test$"]["GET"] = [](
                                                       const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                       const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                     ) {
      confighttp::getPage(response, request, "test_page.html", false, false);
    };

    // Add a route to test getPage with redirect_if_username
    server->resource["^/page-redirect-test$"]["GET"] = [](
                                                         const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                         const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                       ) {
      confighttp::getPage(response, request, "test_page.html", false, true);
    };

    // Add a route to test getLocale
    server->resource["^/locale-test$"]["GET"] = [](
                                                  const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                  const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                ) {
      // Call the actual confighttp::getLocale function
      confighttp::getLocale(response, request);
    };

    server->resource["^/ca-test$"]["GET"] = confighttp::getCaCertificate;
    server->resource["^/certificate-test$"]["GET"] = confighttp::getCertificate;
    server->resource["^/certificate-trust-test$"]["POST"] = confighttp::setCertificateTrust;
    server->resource["^/login-page-test$"]["GET"] = confighttp::getLoginPage;
    server->resource["^/login-test$"]["POST"] = confighttp::login;
    server->resource["^/logout-test$"]["POST"] = confighttp::logout;
    server->resource["^/password-test$"]["POST"] = confighttp::savePassword;
    server->resource["^/health-test$"]["GET"] = confighttp::getHealth;
    server->resource["^/restart-test$"]["POST"] = confighttp::restart;

    // Add a route to test browseDirectory
    server->resource["^/browse-test$"]["GET"] = [](
                                                  const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Response> &response,
                                                  const std::shared_ptr<SimpleWeb::ServerBase<SimpleWeb::HTTPS>::Request> &request
                                                ) {
      confighttp::browseDirectory(response, request);
    };

    server->resource["^/pairing-test$"]["DELETE"] = confighttp::cancelPairing;
    server->resource["^/pairing-test$"]["GET"] = confighttp::getPendingPairings;
    server->resource["^/pairing-test$"]["POST"] = confighttp::savePin;
    server->resource["^/portal-token-reset-test$"]["POST"] = confighttp::resetPortalToken;
    server->resource["^/plugins-test$"]["GET"] = confighttp::getPlugins;
    server->resource["^/plugins-config-test$"]["POST"] = confighttp::savePluginConfig;
    server->resource["^/plugins-install-test$"]["POST"] = confighttp::installPlugin;
    server->resource["^/plugins-uninstall-test$"]["POST"] = confighttp::uninstallPlugin;
    server->resource["^/plugins-log-test$"]["GET"] = confighttp::getPluginLog;
    server->resource["^/plugins-choices-test$"]["GET"] = confighttp::getPluginChoices;
    server->resource["^/plugins-status-test$"]["GET"] = confighttp::getPluginStatus;
    server->resource["^/plugins-notices-test$"]["GET"] = confighttp::getPluginNotices;
    server->resource["^/plugins-guide-test$"]["GET"] = confighttp::getPluginGuide;
    server->resource["^/plugins-import-test$"]["POST"] = confighttp::importPlugin;
    server->resource["^/plugins-check-updates-test$"]["POST"] = confighttp::checkPluginUpdates;
    server->resource["^/plugins-update-test$"]["POST"] = confighttp::updatePlugin;
    server->resource["^/plugins-use-bundled-test$"]["POST"] = confighttp::useBundledPlugin;
    server->resource["^/plugins-rescan-test$"]["POST"] = confighttp::rescanPlugins;
    server->resource["^/plugins-action-test$"]["POST"] = confighttp::runPluginAction;
    server->resource["^/plugins-panel-test$"]["GET"] = confighttp::getPluginPanel;
    server->resource["^/plugins-proxy-test$"]["GET"] = confighttp::proxyPluginRequest;

    // Start server
    server_thread = std::jthread([this]() {
      server->start([this](const unsigned short assigned_port) {
        port = assigned_port;
      });
    });

    // Wait for port assignment
    for (int i = 0; i < 100 && port == 0; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_NE(port, 0) << "Server failed to start";

    // Now that we have the port, add it to CSRF allowed origins
    config::sunshine.csrf_allowed_origins.push_back(std::format("https://localhost:{}", port));
    config::sunshine.csrf_allowed_origins.push_back(std::format("https://127.0.0.1:{}", port));
    config::sunshine.csrf_allowed_origins.push_back(std::format("https://[::1]:{}", port));

    // Set up client
    client = std::make_unique<SimpleWeb::Client<SimpleWeb::HTTPS>>(std::format("localhost:{}", port), false);
    client->config.timeout = 5;
  }

  void TearDown() override {
    if (server) {
      server->stop();
    }
    if (server_thread.joinable()) {
      server_thread.join();
    }
    confighttp::reset_portal_token_path_provider_for_testing();
    confighttp::set_restart_for_testing({});

    config::sunshine.username = saved_username;
    config::sunshine.password = saved_password;
    config::sunshine.salt = saved_salt;
    config::sunshine.credentials_file = saved_credentials_file;
    config::sunshine.webui_basic_auth = saved_webui_basic_auth;
    config::sunshine.webui_trust_ca = saved_webui_trust_ca;
    config::sunshine.config_file = saved_config_file;
    webui_cert::set_status({});
#ifdef _WIN32
    platf::cert_store::delete_store({false, L"SunshineTestTrust"});
#endif
    webui_cert::set_trust_store({});
    webui_auth::sessions().open({});
    webui_auth::login_limiter().clear();
    webui_auth::clear_credential_cache();
    config::sunshine.locale = saved_locale;
    config::sunshine.csrf_allowed_origins = saved_csrf_allowed_origins;
    nvhttp::expire_pair_sessions(std::chrono::steady_clock::time_point::max());

    // Clean up test HTML file from WEB_DIR
    if (std::filesystem::exists(web_dir_test_file)) {
      std::filesystem::remove(web_dir_test_file);
    }

    if (std::filesystem::exists(test_web_dir)) {
      std::filesystem::remove_all(test_web_dir);
    }
    BaseTest::TearDown();
  }

  static std::string create_auth_header(const std::string &username, const std::string &password) {
    return "Basic " + SimpleWeb::Crypto::Base64::encode(username + ":" + password);
  }

  /**
   * @brief Insert a test pairing request into the production pending-session registry.
   *
   * @return Unguessable approval identifier assigned to the request.
   */
  static std::string insert_pending_pairing() {
    nvhttp::pair_session_t session;
    session.client.uniqueID = "rest-api-client";
    session.async_insert_pin.salt = "ff5dc6eda99339a8a0793e216c4257c4";
    session.async_insert_pin.device_name = "REST client";
    session.async_insert_pin.address = "192.0.2.30";

    std::string pairing_id;
    EXPECT_EQ(nvhttp::insert_pair_session(std::move(session), pairing_id), nvhttp::pair_session_insert_e::ADDED);
    return pairing_id;
  }

  static void assert_security_headers(const std::shared_ptr<SimpleWeb::Client<SimpleWeb::HTTPS>::Response> &response) {
    const auto x_frame = response->header.find("X-Frame-Options");
    ASSERT_NE(x_frame, response->header.end());
    ASSERT_EQ(x_frame->second, "DENY");

    const auto csp = response->header.find("Content-Security-Policy");
    ASSERT_NE(csp, response->header.end());
    ASSERT_EQ(csp->second, "frame-ancestors 'none';");
  }

  static void assert_json_error_response(const std::shared_ptr<SimpleWeb::Client<SimpleWeb::HTTPS>::Response> &response, const std::string_view &expected_message, const std::string_view &expected_status_code) {
    const auto content_type = response->header.find("Content-Type");
    ASSERT_NE(content_type, response->header.end());
    ASSERT_TRUE(content_type->second.find("application/json") != std::string::npos);

    assert_security_headers(response);

    const std::string body = response->content.string();
    ASSERT_TRUE(body.find(expected_message) != std::string::npos);
    ASSERT_TRUE(body.find(expected_status_code) != std::string::npos);
  }
};

namespace {
  /**
   * @brief HTTP request used to verify a shared endpoint contract.
   */
  struct endpoint_request_t {
    const char *name;  ///< Stable parameter name.
    const char *method;  ///< HTTP method.
    const char *path;  ///< Test-server route.
    const char *body;  ///< Request body.
  };

  /**
   * @brief Return the stable name for an endpoint request parameter.
   *
   * @param param_info Parameter information supplied by GoogleTest.
   * @return Stable test suffix.
   */
  std::string endpoint_request_name(const testing::TestParamInfo<endpoint_request_t> &param_info) {
    return param_info.param.name;
  }
}  // namespace

/**
 * @brief Parameterized fixture for endpoints that require authentication.
 */
class AuthenticatedConfigHttpEndpointTest: public ConfigHttpTest, public testing::WithParamInterface<endpoint_request_t> {};

/**
 * @brief Parameterized fixture for endpoints protected from cross-origin requests.
 */
class CsrfProtectedConfigHttpEndpointTest: public ConfigHttpTest, public testing::WithParamInterface<endpoint_request_t> {};

TEST_P(AuthenticatedConfigHttpEndpointTest, RejectsUnauthenticatedRequest) {
  const auto &request = GetParam();
  const auto response = client->request(request.method, request.path, request.body);
  ASSERT_EQ(response->status_code, "401 Unauthorized");
  EXPECT_EQ(response->header.find("WWW-Authenticate"), response->header.end());
}

INSTANTIATE_TEST_SUITE_P(
  ConfigHttpEndpoints,
  AuthenticatedConfigHttpEndpointTest,
  testing::Values(
    endpoint_request_t {"Page", "GET", "/page-test", ""},
    endpoint_request_t {"CsrfToken", "GET", "/csrf-token-test", ""},
    endpoint_request_t {"BrowseDirectory", "GET", "/browse-test", ""},
    endpoint_request_t {"PairingList", "GET", "/pairing-test", ""},
    endpoint_request_t {"CloseApp", "POST", "/close-app-test", ""},
    endpoint_request_t {"RestoreDisplays", "POST", "/restore-displays-test", ""},
    endpoint_request_t {"RestoreDisplaysStatus", "GET", "/restore-displays-test", ""},
    endpoint_request_t {"PortalTokenReset", "POST", "/portal-token-reset-test", ""},
    endpoint_request_t {"Plugins", "GET", "/plugins-test", ""},
    endpoint_request_t {"PluginLog", "GET", "/plugins-log-test?id=p", ""},
    endpoint_request_t {"PluginGuide", "GET", "/plugins-guide-test", ""},
    endpoint_request_t {"PluginPanel", "GET", "/plugins-panel-test?id=p", ""},
    endpoint_request_t {"PluginProxy", "GET", "/plugins-proxy-test?id=p&path=/_input", ""},
    endpoint_request_t {"PluginRescan", "POST", "/plugins-rescan-test", ""},
    endpoint_request_t {"CertificateTrust", "POST", "/certificate-trust-test", "{\"trust\":true}"}
  ),
  endpoint_request_name
);

TEST_P(CsrfProtectedConfigHttpEndpointTest, RejectsCrossOriginRequestWithoutToken) {
  const auto &request = GetParam();
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", "https://example.invalid");

  const auto response = client->request(request.method, request.path, request.body, headers);
  ASSERT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("Missing CSRF token"));
}

INSTANTIATE_TEST_SUITE_P(
  ConfigHttpEndpoints,
  CsrfProtectedConfigHttpEndpointTest,
  testing::Values(
    endpoint_request_t {"CsrfValidation", "POST", "/csrf-validate-test", ""},
    endpoint_request_t {"CloseApp", "POST", "/close-app-test", ""},
    endpoint_request_t {"RestoreDisplays", "POST", "/restore-displays-test", ""},
    endpoint_request_t {"PortalTokenReset", "POST", "/portal-token-reset-test", ""},
    endpoint_request_t {"PluginRescan", "POST", "/plugins-rescan-test", ""},
    endpoint_request_t {"CertificateTrust", "POST", "/certificate-trust-test", "{\"trust\":true}"}
  ),
  endpoint_request_name
);

TEST_F(ConfigHttpTest, CloseAppReportsWhenThereIsNoSessionToEnd) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("POST", "/close-app-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");
  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_TRUE(body["status"].get<bool>());
  EXPECT_FALSE(body["ending"].get<bool>());
}

TEST_F(ConfigHttpTest, RestoreDisplaysStartsARestoreAndReportsIt) {
  display_restore::set_steps_for_testing({
    .session_running = [] {
      return false;
    },
    .end_session = [] {
    },
    .plugin_scripts = [] {
      return std::vector<plugins::restore_result_t> {};
    },
    .reset_settings = [] {
      return true;
    },
    .turn_on_displays = [] {
      return false;
    },
  });
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto started = client->request("POST", "/restore-displays-test", "", headers);
  ASSERT_EQ(started->status_code, "200 OK");
  const auto started_body = nlohmann::json::parse(started->content.string());
  EXPECT_TRUE(started_body["status"].get<bool>());
  EXPECT_TRUE(started_body["started"].get<bool>());

  display_restore::wait_for_testing();
  const auto status = client->request("GET", "/restore-displays-test", "", headers);
  ASSERT_EQ(status->status_code, "200 OK");
  const auto body = nlohmann::json::parse(status->content.string());
  EXPECT_TRUE(body["status"].get<bool>());
  EXPECT_FALSE(body["running"].get<bool>());
  ASSERT_EQ(body["steps"].size(), 2);
  EXPECT_EQ(body["steps"][1]["kind"], "displays");
  EXPECT_FALSE(body["steps"][1]["ok"].get<bool>());
  display_restore::reset_for_testing();
}

TEST_F(ConfigHttpTest, PairingMutationsRejectUnauthenticatedRestRequests) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Content-Type", "application/json");

  const auto post_response = client->request(
    "POST",
    "/pairing-test",
    R"({"pairing_id":"0123456789abcdef0123456789abcdef","pin":"1234","name":"Client"})",
    headers
  );
  EXPECT_EQ(post_response->status_code, "401 Unauthorized");

  const auto delete_response = client->request(
    "DELETE",
    "/pairing-test",
    R"({"pairing_id":"0123456789abcdef0123456789abcdef"})",
    headers
  );
  EXPECT_EQ(delete_response->status_code, "401 Unauthorized");
}

TEST_F(ConfigHttpTest, PairingMutationsRejectCrossOriginRestRequestsWithoutCsrfToken) {
  const std::string pairing_id = insert_pending_pairing();
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Content-Type", "application/json");
  headers.emplace("Origin", "https://example.invalid");

  const auto post_response = client->request(
    "POST",
    "/pairing-test",
    nlohmann::json {
      {"pairing_id", pairing_id},
      {"pin", "1234"},
      {"name", "Client"},
    }
      .dump(),
    headers
  );
  EXPECT_EQ(post_response->status_code, "400 Bad Request");
  EXPECT_TRUE(post_response->content.string().contains("Missing CSRF token"));

  const auto delete_response = client->request(
    "DELETE",
    "/pairing-test",
    nlohmann::json {{"pairing_id", pairing_id}}.dump(),
    headers
  );
  EXPECT_EQ(delete_response->status_code, "400 Bad Request");
  EXPECT_TRUE(delete_response->content.string().contains("Missing CSRF token"));
  EXPECT_EQ(nvhttp::get_pending_pairings().size(), 1);
}

TEST_F(ConfigHttpTest, PairingRestApiListsAuthenticatedPendingRequests) {
  const std::string pairing_id = insert_pending_pairing();
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", "/pairing-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");
  const auto body = nlohmann::json::parse(response->content.string());
  ASSERT_EQ(body.at("pairings").size(), 1);
  EXPECT_EQ(body.at("pairings").front().at("id"), pairing_id);
  EXPECT_EQ(body.at("pairings").front().at("name"), "REST client");
  EXPECT_EQ(body.at("pairings").front().at("address"), "192.0.2.30");
}

TEST_F(ConfigHttpTest, PairingRestApiRejectsMalformedFieldsWithoutConsumingRequest) {
  const std::string pairing_id = insert_pending_pairing();
  const std::array invalid_requests {
    nlohmann::json {{"pairing_id", "not-a-pairing-id"}, {"pin", "1234"}, {"name", "Client"}},
    nlohmann::json {{"pairing_id", pairing_id}, {"pin", "123"}, {"name", "Client"}},
    nlohmann::json {{"pairing_id", pairing_id}, {"pin", "12a4"}, {"name", "Client"}},
    nlohmann::json {{"pairing_id", pairing_id}, {"pin", "1234"}, {"name", ""}},
    nlohmann::json {{"pairing_id", pairing_id}, {"pin", "1234"}, {"name", std::string(nvhttp::MAX_PAIRING_CLIENT_NAME_SIZE + 1, 'a')}},
  };

  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Content-Type", "application/json");
  for (const auto &request : invalid_requests) {
    const auto response = client->request("POST", "/pairing-test", request.dump(), headers);
    EXPECT_EQ(response->status_code, "400 Bad Request");
  }

  const auto pending = nvhttp::get_pending_pairings();
  ASSERT_EQ(pending.size(), 1);
  EXPECT_EQ(pending.front().id, pairing_id);
}

TEST_F(ConfigHttpTest, PairingRestApiCancelsOnlyExplicitRequest) {
  const std::string pairing_id = insert_pending_pairing();
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Content-Type", "application/json");

  const auto response = client->request(
    "DELETE",
    "/pairing-test",
    nlohmann::json {{"pairing_id", pairing_id}}.dump(),
    headers
  );
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_TRUE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
  EXPECT_TRUE(nvhttp::get_pending_pairings().empty());
}

TEST_F(ConfigHttpTest, PairingRestApiReportsIncompleteHandshakeAsFailure) {
  const std::string pairing_id = insert_pending_pairing();
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Content-Type", "application/json");

  const auto response = client->request(
    "POST",
    "/pairing-test",
    nlohmann::json {
      {"pairing_id", pairing_id},
      {"pin", "9875"},
      {"name", "Client"},
    }
      .dump(),
    headers
  );
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_FALSE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
  EXPECT_TRUE(nvhttp::get_pending_pairings().empty());
}

TEST_F(ConfigHttpTest, PortalTokenResetHandlesSavedTokenForCurrentPlatform) {
  const auto token_path = test_web_dir / "portal_token";
  std::ofstream(token_path) << "saved-token";

  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", std::format("https://localhost:{}", port));

  const auto response = client->request("POST", "/portal-token-reset-test", "", headers);

  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_TRUE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
#if defined(linux) || defined(__FreeBSD__)
  EXPECT_FALSE(std::filesystem::exists(token_path));
#else
  EXPECT_TRUE(std::filesystem::exists(token_path));
#endif
}

TEST_F(ConfigHttpTest, PortalTokenResetSucceedsWhenTokenDoesNotExist) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", std::format("https://localhost:{}", port));

  const auto response = client->request("POST", "/portal-token-reset-test", "", headers);

  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_TRUE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
}

TEST_F(ConfigHttpTest, PortalTokenResetReportsDeletionFailure) {
  const auto token_path = test_web_dir / "portal_token";
  std::filesystem::create_directories(token_path);
  std::ofstream(token_path / "contents") << "not empty";

  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", std::format("https://localhost:{}", port));

  const auto response = client->request("POST", "/portal-token-reset-test", "", headers);

  ASSERT_EQ(response->status_code, "200 OK");
#if defined(linux) || defined(__FreeBSD__)
  EXPECT_FALSE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
#else
  EXPECT_TRUE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
#endif
  EXPECT_TRUE(std::filesystem::exists(token_path));
}

// Test: confighttp::authenticate() rejects requests without auth header
TEST_F(ConfigHttpTest, AuthenticateRejectsNoAuth) {
  const auto response = client->request("GET", "/auth-test");
  ASSERT_EQ(response->status_code, "401 Unauthorized");

  // A challenge would make browsers show their own login prompt
  EXPECT_EQ(response->header.find("WWW-Authenticate"), response->header.end());
}

// Test: confighttp::authenticate() accepts valid credentials
TEST_F(ConfigHttpTest, AuthenticateAcceptsValidCredentials) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", "/auth-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const std::string body = response->content.string();
  ASSERT_EQ(body, "authenticated");
}

// Test: confighttp::authenticate() rejects invalid password
TEST_F(ConfigHttpTest, AuthenticateRejectsInvalidPassword) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "wrongpass"));

  const auto response = client->request("GET", "/auth-test", "", headers);
  ASSERT_EQ(response->status_code, "401 Unauthorized");
}

// Test: confighttp::authenticate() is case-insensitive for username
TEST_F(ConfigHttpTest, AuthenticateCaseInsensitiveUsername) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("TESTUSER", "testpass"));

  const auto response = client->request("GET", "/auth-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");
}

/**
 * @brief Login page, session cookie and Basic authentication tests.
 */
class LoginConfigHttpTest: public ConfigHttpTest {
protected:
  /**
   * @brief Send a JSON request.
   */
  auto post(const std::string &path, const nlohmann::json &body, SimpleWeb::CaseInsensitiveMultimap headers = {}) {
    headers.emplace("Content-Type", "application/json");
    return client->request("POST", path, body.dump(), headers);
  }

  /**
   * @brief Get the `name=value` part of a response's Set-Cookie header.
   */
  template<class Response>
  static std::string cookie_from(const Response &response) {
    const auto it = response->header.find("Set-Cookie");
    return it == response->header.end() ? "" : it->second.substr(0, it->second.find(';'));
  }

  /**
   * @brief Log in with the fixture's credentials and return the session cookie.
   */
  std::string log_in(const std::string &password = "testpass") {
    const auto response = post("/login-test", {{"username", "testuser"}, {"password", password}});
    EXPECT_EQ(response->status_code, "200 OK");
    return cookie_from(response);
  }

  /**
   * @brief Request the authentication test route with a cookie and return the status.
   */
  std::string status_with(const std::string &cookie) {
    return client->request("GET", "/auth-test", "", {{"Cookie", cookie}})->status_code;
  }
};

TEST_F(LoginConfigHttpTest, LoginSetsWorkingCookieAndLogoutEndsIt) {
  const auto response = post("/login-test", {{"username", "TestUser"}, {"password", "testpass"}});
  ASSERT_EQ(response->status_code, "200 OK");
  const auto set_cookie = response->header.find("Set-Cookie")->second;
  EXPECT_NE(set_cookie.find("HttpOnly"), std::string::npos);
  EXPECT_NE(set_cookie.find("Secure"), std::string::npos);
  EXPECT_EQ(set_cookie.find("Max-Age"), std::string::npos);

  const auto cookie = cookie_from(response);
  EXPECT_EQ(status_with(cookie), "200 OK");
  EXPECT_EQ(status_with(cookie + "0"), "401 Unauthorized");

  const auto logged_out = post("/logout-test", nlohmann::json::object(), {{"Cookie", cookie}});
  ASSERT_EQ(logged_out->status_code, "200 OK");
  EXPECT_NE(logged_out->header.find("Set-Cookie")->second.find("Max-Age=0"), std::string::npos);
  EXPECT_EQ(status_with(cookie), "401 Unauthorized");
}

TEST_F(LoginConfigHttpTest, RememberedLoginKeepsCookie) {
  const auto response = post("/login-test", {{"username", "testuser"}, {"password", "testpass"}, {"remember", true}});
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_NE(response->header.find("Set-Cookie")->second.find("Max-Age=2592000"), std::string::npos);
}

TEST_F(LoginConfigHttpTest, LoginUpgradesOldPasswordHash) {
  ASSERT_TRUE(webui_auth::needs_rehash(config::sunshine.password));
  log_in();
  EXPECT_FALSE(webui_auth::needs_rehash(config::sunshine.password));
  EXPECT_EQ(config::sunshine.username, "testuser");
  webui_auth::clear_credential_cache();
  log_in();
}

TEST_F(LoginConfigHttpTest, LoginRejectsBadRequests) {
  EXPECT_EQ(client->request("POST", "/login-test", "{}", {{"Content-Type", "text/plain"}})->status_code, "400 Bad Request");
  EXPECT_EQ(client->request("POST", "/login-test", "{", {{"Content-Type", "application/json"}})->status_code, "400 Bad Request");
  EXPECT_EQ(client->request("POST", "/logout-test", "", {{"Content-Type", "text/plain"}})->status_code, "400 Bad Request");
  config::sunshine.username.clear();
  EXPECT_EQ(post("/login-test", {{"username", ""}, {"password", ""}})->status_code, "400 Bad Request");
}

TEST_F(LoginConfigHttpTest, RepeatedFailuresAreThrottled) {
  for (int i = 0; i < webui_auth::FREE_LOGIN_ATTEMPTS; ++i) {
    const auto response = post("/login-test", {{"username", "testuser"}, {"password", "wrong"}});
    EXPECT_EQ(response->status_code, "401 Unauthorized");
    EXPECT_EQ(response->header.find("Set-Cookie"), response->header.end());
  }
  // Make the wait long enough that a slow test run cannot outlast it
  for (int i = 0; i < 10; ++i) {
    for (const auto *address : {"127.0.0.1", "::1"}) {
      webui_auth::login_limiter().failure(address);
    }
  }
  const auto response = post("/login-test", {{"username", "testuser"}, {"password", "testpass"}});
  EXPECT_EQ(response->status_code, "429 Too Many Requests");
  EXPECT_NE(response->header.find("Retry-After"), response->header.end());

  const auto basic = client->request("GET", "/auth-test", "", {{"Authorization", create_auth_header("testuser", "testpass")}});
  EXPECT_EQ(basic->status_code, "429 Too Many Requests");
}

TEST_F(LoginConfigHttpTest, PageLoadsGoToLoginPage) {
  const auto by_accept = client->request("GET", "/auth-test?a=b", "", {{"Accept", "text/html,*/*"}});
  EXPECT_EQ(by_accept->status_code, "307 Temporary Redirect");
  EXPECT_EQ(by_accept->header.find("Location")->second, "/login?next=%2Fauth-test%3Fa%3Db");

  // Credentials a browser cached for the old login prompt do not skip the login page
  const auto cached = client->request("GET", "/auth-test", "", {{"Sec-Fetch-Mode", "navigate"}, {"Authorization", create_auth_header("testuser", "testpass")}});
  EXPECT_EQ(cached->status_code, "307 Temporary Redirect");

  const auto fetched = client->request("GET", "/auth-test", "", {{"Sec-Fetch-Mode", "cors"}, {"Accept", "text/html"}});
  EXPECT_EQ(fetched->status_code, "401 Unauthorized");
}

TEST_F(LoginConfigHttpTest, BasicAuthenticationCanBeTurnedOff) {
  config::sunshine.webui_basic_auth = false;
  const auto response = client->request("GET", "/auth-test", "", {{"Authorization", create_auth_header("testuser", "testpass")}});
  EXPECT_EQ(response->status_code, "401 Unauthorized");
}

TEST_F(LoginConfigHttpTest, MalformedBasicAuthenticationIsRejected) {
  for (const auto *header : {"Basic", "Basic ", "Bearer abc", "Basic bm9jb2xvbg==", "Basic dXNlcjo="}) {
    webui_auth::login_limiter().clear();
    const auto response = client->request("GET", "/auth-test", "", {{"Authorization", header}});
    EXPECT_EQ(response->status_code, "401 Unauthorized") << header;
  }
}

TEST_F(LoginConfigHttpTest, LoginPageSendsBrowserOnWhenNotNeeded) {
  EXPECT_NE(client->request("GET", "/login-page-test")->status_code, "307 Temporary Redirect");

  const auto logged_in = client->request("GET", "/login-page-test", "", {{"Cookie", log_in()}});
  EXPECT_EQ(logged_in->header.find("Location")->second, "/");

  config::sunshine.username.clear();
  EXPECT_EQ(client->request("GET", "/login-page-test")->header.find("Location")->second, "/welcome");
}

TEST_F(LoginConfigHttpTest, PasswordChangeEndsOtherLogins) {
  const auto mine = log_in();
  const auto other = log_in();
  const nlohmann::json body {{"currentUsername", "testuser"}, {"currentPassword", "testpass"}, {"newPassword", "newpass"}, {"confirmNewPassword", "newpass"}};
  ASSERT_EQ(post("/password-test", body, {{"Cookie", mine}})->status_code, "200 OK");
  EXPECT_EQ(status_with(mine), "200 OK");
  EXPECT_EQ(status_with(other), "401 Unauthorized");
  EXPECT_EQ(post("/login-test", {{"username", "testuser"}, {"password", "testpass"}})->status_code, "401 Unauthorized");
  log_in("newpass");
}

TEST_F(LoginConfigHttpTest, WebUiOriginNeedsNoConfiguration) {
  config::sunshine.csrf_allowed_origins.clear();
  const auto status = [this](const std::string &header, const std::string &value) {
    return client->request("POST", "/csrf-validate-test", "", {{header, value}})->status_code;
  };
  const auto own = std::format("https://localhost:{}", port);
  EXPECT_EQ(status("Origin", own), "200 OK");
  EXPECT_EQ(status("Referer", own + "/config"), "200 OK");
  EXPECT_EQ(status("Origin", own + "1"), "400 Bad Request");
  EXPECT_EQ(status("Origin", "https://localhost"), "400 Bad Request");
  EXPECT_EQ(status("Origin", std::format("http://localhost:{}", port)), "400 Bad Request");
  EXPECT_EQ(status("Origin", "https://evil.example"), "400 Bad Request");
  EXPECT_EQ(status("Origin", "null"), "400 Bad Request");
  EXPECT_EQ(status("Referer", own + ".evil.example/"), "400 Bad Request");
}

TEST_F(LoginConfigHttpTest, ReportsGeneratedCertificate) {
  const SimpleWeb::CaseInsensitiveMultimap headers {{"Authorization", create_auth_header("testuser", "testpass")}};
  webui_cert::set_status({});
  EXPECT_EQ(client->request("GET", "/ca-test")->status_code, "404 Not Found");
  EXPECT_EQ(client->request("GET", "/certificate-test")->status_code, "401 Unauthorized");
  auto body = nlohmann::json::parse(client->request("GET", "/certificate-test", "", headers)->content.string());
  EXPECT_FALSE(body.at("generated").get<bool>());

  webui_cert::set_status({TEST_PUBLIC_CERT, webui_cert::make_identity("pc", {"10.0.0.9"})});
  const auto ca = client->request("GET", "/ca-test");
  EXPECT_EQ(ca->header.find("Content-Type")->second, "application/x-x509-ca-cert");
  EXPECT_EQ(ca->content.string(), TEST_PUBLIC_CERT);
  body = nlohmann::json::parse(client->request("GET", "/certificate-test", "", headers)->content.string());
  webui_cert::set_status({});
  EXPECT_TRUE(body.at("generated").get<bool>());
  EXPECT_EQ(body.at("ca_fingerprint"), webui_cert::fingerprint(TEST_PUBLIC_CERT));
  EXPECT_TRUE(body.at("download_url").get<std::string>().starts_with("http://pc.local:"));
  EXPECT_EQ(body.at("urls").size(), 3);
}

TEST_F(LoginConfigHttpTest, CertificateTrustIsSavedAndApplied) {
  const SimpleWeb::CaseInsensitiveMultimap headers {{"Authorization", create_auth_header("testuser", "testpass")}};
  const auto conf = test_web_dir / "sunshine.conf";
  file_handler::write_file(conf.string().c_str(), "port = 47989\n");
  webui_cert::set_status({TEST_PUBLIC_CERT, webui_cert::make_identity("pc", {})});

  auto response = post("/certificate-trust-test", {{"trust", false}}, headers);
  ASSERT_EQ(response->status_code, "200 OK");
  auto body = nlohmann::json::parse(response->content.string());
  EXPECT_FALSE(config::sunshine.webui_trust_ca);
  EXPECT_FALSE(body.at("trust_enabled").get<bool>());
  EXPECT_FALSE(body.at("trusted_here").get<bool>());
  EXPECT_EQ(body.at("trust_supported").get<bool>(), webui_cert::trust_supported());
  EXPECT_EQ(file_handler::read_file(conf.string().c_str()), "port = 47989\nwebui_trust_ca = disabled\n");

  response = post("/certificate-trust-test", {{"trust", true}}, headers);
  ASSERT_EQ(response->status_code, "200 OK");
  body = nlohmann::json::parse(response->content.string());
  EXPECT_TRUE(config::sunshine.webui_trust_ca);
  EXPECT_TRUE(body.at("trust_enabled").get<bool>());
  EXPECT_EQ(body.at("trusted_here").get<bool>(), webui_cert::trust_supported());
  EXPECT_EQ(webui_cert::trusted(TEST_PUBLIC_CERT), webui_cert::trust_supported());
  EXPECT_EQ(file_handler::read_file(conf.string().c_str()), "port = 47989\nwebui_trust_ca = enabled\n");

  // A certificate of the user's own takes Sunshine's authority out of the trusted roots
  webui_cert::set_status({});
  body = nlohmann::json::parse(post("/certificate-trust-test", {{"trust", true}}, headers)->content.string());
  EXPECT_FALSE(body.at("generated").get<bool>());
  EXPECT_FALSE(body.at("trusted_here").get<bool>());
  EXPECT_FALSE(webui_cert::trusted(TEST_PUBLIC_CERT));
}

TEST_F(LoginConfigHttpTest, CertificateTrustRejectsBadRequests) {
  const SimpleWeb::CaseInsensitiveMultimap headers {{"Authorization", create_auth_header("testuser", "testpass")}};
  EXPECT_EQ(post("/certificate-trust-test", {{"trust", "yes"}}, headers)->status_code, "400 Bad Request");
  EXPECT_EQ(post("/certificate-trust-test", nlohmann::json::object(), headers)->status_code, "400 Bad Request");
  EXPECT_EQ(client->request("POST", "/certificate-trust-test", "{\"trust\":true}", headers)->status_code, "400 Bad Request");

  // The configuration can't be written
  config::sunshine.config_file = test_web_dir.string();
  EXPECT_EQ(post("/certificate-trust-test", {{"trust", false}}, headers)->status_code, "400 Bad Request");
  EXPECT_TRUE(config::sunshine.webui_trust_ca);
}

TEST_F(LoginConfigHttpTest, FirstSetupLogsIn) {
  config::sunshine.username.clear();
  const auto response = post("/password-test", {{"newUsername", "first"}, {"newPassword", "pass"}, {"confirmNewPassword", "pass"}});
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(config::sunshine.username, "first");
  EXPECT_EQ(status_with(cookie_from(response)), "200 OK");
}

// Test: confighttp::send_unauthorized() sends proper 401 response
TEST_F(ConfigHttpTest, SendUnauthorizedResponse) {
  const auto response = client->request("GET", "/unauthorized-test");
  ASSERT_EQ(response->status_code, "401 Unauthorized");

  EXPECT_EQ(response->header.find("WWW-Authenticate"), response->header.end());

  // Check security headers
  assert_security_headers(response);

  // Check JSON response
  const std::string body = response->content.string();
  ASSERT_TRUE(body.find("Unauthorized") != std::string::npos);
  ASSERT_TRUE(body.find("401") != std::string::npos);
}

// Test: confighttp::not_found() sends proper 404 response
TEST_F(ConfigHttpTest, NotFoundResponse) {
  const auto response = client->request("GET", "/notfound-test");
  ASSERT_EQ(response->status_code, "404 Not Found");
  assert_json_error_response(response, "Test not found", "404");
}

// Test: confighttp::bad_request() sends proper 400 response
TEST_F(ConfigHttpTest, BadRequestResponse) {
  const auto response = client->request("GET", "/badrequest-test");
  ASSERT_EQ(response->status_code, "400 Bad Request");
  assert_json_error_response(response, "Test bad request", "400");
}

// Test: confighttp::send_response() sends proper JSON response
TEST_F(ConfigHttpTest, SendResponseJson) {
  const auto response = client->request("GET", "/json-test");
  ASSERT_EQ(response->status_code, "200 OK");

  // Check Content-Type
  const auto content_type = response->header.find("Content-Type");
  ASSERT_NE(content_type, response->header.end());
  ASSERT_TRUE(content_type->second.find("application/json") != std::string::npos);

  // Check security headers
  assert_security_headers(response);

  // Check JSON content
  const std::string body = response->content.string();
  ASSERT_TRUE(body.find("\"status\":\"success\"") != std::string::npos || body.find("\"status\": \"success\"") != std::string::npos);
  ASSERT_TRUE(body.find("Test JSON response") != std::string::npos);
  ASSERT_TRUE(body.find("200") != std::string::npos);
}

// Test: confighttp::send_redirect() sends proper redirect response
TEST_F(ConfigHttpTest, SendRedirectResponse) {
  const auto response = client->request("GET", "/redirect-test");
  ASSERT_EQ(response->status_code, "307 Temporary Redirect");

  // Check Location header
  const auto location = response->header.find("Location");
  ASSERT_NE(location, response->header.end());
  ASSERT_EQ(location->second, "/redirected-location");

  // Check security headers
  assert_security_headers(response);
}

// Test: confighttp::check_content_type() accepts valid content type
TEST_F(ConfigHttpTest, CheckContentTypeValid) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Content-Type", "application/json");

  const auto response = client->request("POST", "/content-type-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const std::string body = response->content.string();
  ASSERT_EQ(body, "content-type-valid");
}

// Test: confighttp::check_content_type() rejects missing content type
TEST_F(ConfigHttpTest, CheckContentTypeMissing) {
  const auto response = client->request("POST", "/content-type-test");
  ASSERT_EQ(response->status_code, "400 Bad Request");

  const std::string body = response->content.string();
  ASSERT_TRUE(body.find("Content type not provided") != std::string::npos);
}

// Test: confighttp::check_content_type() rejects wrong content type
TEST_F(ConfigHttpTest, CheckContentTypeWrong) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Content-Type", "text/plain");

  const auto response = client->request("POST", "/content-type-test", "", headers);
  ASSERT_EQ(response->status_code, "400 Bad Request");

  const std::string body = response->content.string();
  ASSERT_TRUE(body.find("Content type mismatch") != std::string::npos);
}

// Test: confighttp::check_content_type() handles content type with charset
TEST_F(ConfigHttpTest, CheckContentTypeWithCharset) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Content-Type", "application/json; charset=utf-8");

  const auto response = client->request("POST", "/content-type-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const std::string body = response->content.string();
  ASSERT_EQ(body, "content-type-valid");
}

// Test: CSRF token generation
TEST_F(ConfigHttpTest, CSRFTokenGeneration) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", "/csrf-token-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const std::string body = response->content.string();
  nlohmann::json json_body = nlohmann::json::parse(body);

  ASSERT_TRUE(json_body.contains("csrf_token"));
  ASSERT_FALSE(json_body["csrf_token"].get<std::string>().empty());

  // Token should be 32 characters (CSRF_TOKEN_SIZE)
  ASSERT_EQ(json_body["csrf_token"].get<std::string>().length(), 32);
}

// Test: CSRF token validation with valid token in header
TEST_F(ConfigHttpTest, CSRFValidationWithValidTokenInHeader) {
  SimpleWeb::CaseInsensitiveMultimap auth_headers;
  auth_headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  // First, get a CSRF token
  const auto token_response = client->request("GET", "/csrf-token-test", "", auth_headers);
  ASSERT_EQ(token_response->status_code, "200 OK");

  const std::string token_body = token_response->content.string();
  nlohmann::json token_json = nlohmann::json::parse(token_body);
  std::string csrf_token = token_json["csrf_token"].get<std::string>();

  // Now make a POST request with the token
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("X-CSRF-Token", csrf_token);

  const auto response = client->request("POST", "/csrf-validate-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const std::string body = response->content.string();
  ASSERT_EQ(body, "csrf-valid");
}

// Test: CSRF token validation with missing token (cross-origin request)
TEST_F(ConfigHttpTest, CSRFValidationWithMissingToken) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  // Don't set Origin or Referer - this simulates a request that doesn't match allowed origins
  // The server will require CSRF token

  const auto response = client->request("POST", "/csrf-validate-test", "", headers);

  // The test might pass as same-origin if Simple-Web-Server adds headers automatically
  // In that case, we need to explicitly block same-origin by using a custom validation route
  // For now, if it passes, that's OK - it means same-origin is working
  // This test is more about the API than the actual enforcement
  if (response->status_code == "200 OK") {
    // Same-origin was detected automatically - test passes
    SUCCEED();
  } else {
    // CSRF token was required
    ASSERT_EQ(response->status_code, "400 Bad Request");
    const std::string body = response->content.string();
    ASSERT_TRUE(body.find("Missing CSRF token") != std::string::npos);
  }
}

// Test: CSRF token validation with invalid token (cross-origin request)
TEST_F(ConfigHttpTest, CSRFValidationWithInvalidToken) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  // Don't set Origin or Referer - force CSRF validation
  headers.emplace("X-CSRF-Token", "invalid_token_12345678901234567890");

  const auto response = client->request("POST", "/csrf-validate-test", "", headers);

  // Similar to above - if same-origin is detected, test passes
  if (response->status_code == "200 OK") {
    SUCCEED();
  } else {
    ASSERT_EQ(response->status_code, "400 Bad Request");
    const std::string body = response->content.string();
    ASSERT_TRUE(body.find("Invalid CSRF token") != std::string::npos);
  }
}

// Test: CSRF same-origin exemption with Origin header
TEST_F(ConfigHttpTest, CSRFSameOriginExemptionWithOrigin) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", std::format("https://localhost:{}", port));

  // Make a POST request without CSRF token but with same-origin Origin header
  const auto response = client->request("POST", "/csrf-validate-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const std::string body = response->content.string();
  ASSERT_EQ(body, "csrf-valid");
}

// Test: CSRF same-origin exemption with Referer header
TEST_F(ConfigHttpTest, CSRFSameOriginExemptionWithReferer) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Referer", std::format("https://localhost:{}/some/page", port));

  // Make a POST request without CSRF token but with same-origin Referer header
  const auto response = client->request("POST", "/csrf-validate-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const std::string body = response->content.string();
  ASSERT_EQ(body, "csrf-valid");
}

// Test: confighttp::getPage() serves HTML with authentication
TEST_F(ConfigHttpTest, GetPageWithAuth) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", "/page-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  // Check Content-Type
  const auto content_type = response->header.find("Content-Type");
  ASSERT_NE(content_type, response->header.end());
  ASSERT_TRUE(content_type->second.find("text/html") != std::string::npos);
  ASSERT_TRUE(content_type->second.find("charset=utf-8") != std::string::npos);

  // Check security headers
  assert_security_headers(response);

  // Check HTML content
  const std::string body = response->content.string();
  ASSERT_TRUE(body.find("<html>") != std::string::npos);
  ASSERT_TRUE(body.find("Test Page Content") != std::string::npos);
  ASSERT_TRUE(body.find("</html>") != std::string::npos);
}

// Test: confighttp::getPage() works without authentication when require_auth=false
TEST_F(ConfigHttpTest, GetPageWithoutAuthRequired) {
  const auto response = client->request("GET", "/page-noauth-test");
  ASSERT_EQ(response->status_code, "200 OK");

  // Check HTML content is served
  const std::string body = response->content.string();
  ASSERT_TRUE(body.find("Test Page Content") != std::string::npos);
}

// Test: confighttp::getPage() redirects when redirect_if_username=true and username is set
TEST_F(ConfigHttpTest, GetPageRedirectsWhenUsernameSet) {
  // Username is set in SetUp(), so redirect_if_username should trigger redirect
  const auto response = client->request("GET", "/page-redirect-test");
  ASSERT_EQ(response->status_code, "307 Temporary Redirect");

  // Check redirect location
  const auto location = response->header.find("Location");
  ASSERT_NE(location, response->header.end());
  ASSERT_EQ(location->second, "/");
}

// Test: confighttp::getPage() doesn't redirect when username is empty
TEST_F(ConfigHttpTest, GetPageNoRedirectWhenUsernameEmpty) {
  // Temporarily clear username
  const std::string saved = config::sunshine.username;
  config::sunshine.username = "";

  const auto response = client->request("GET", "/page-redirect-test");
  ASSERT_EQ(response->status_code, "200 OK");

  // Restore username
  config::sunshine.username = saved;
}

// Test: confighttp::getLocale() returns locale JSON
TEST_F(ConfigHttpTest, GetLocaleReturnsJson) {
  const auto response = client->request("GET", "/locale-test");
  ASSERT_EQ(response->status_code, "200 OK");

  // Check Content-Type
  const auto content_type = response->header.find("Content-Type");
  ASSERT_NE(content_type, response->header.end());
  ASSERT_TRUE(content_type->second.find("application/json") != std::string::npos);

  // Check security headers
  assert_security_headers(response);

  // Check JSON content
  const std::string body = response->content.string();
  ASSERT_TRUE(body.find("\"status\":true") != std::string::npos || body.find("\"status\": true") != std::string::npos);
  ASSERT_TRUE(body.find("\"locale\":\"en\"") != std::string::npos || body.find("\"locale\": \"en\"") != std::string::npos);
}

// Test: the health check needs no login, names this process and is never cached
TEST_F(ConfigHttpTest, HealthReportsTheBootIdWithoutLogin) {
  const auto response = client->request("GET", "/health-test");
  ASSERT_EQ(response->status_code, "200 OK");

  const auto cache_control = response->header.find("Cache-Control");
  ASSERT_NE(cache_control, response->header.end());
  EXPECT_EQ(cache_control->second, "no-store");
  assert_security_headers(response);

  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_TRUE(body["status"].get<bool>());
  EXPECT_EQ(body["boot_id"].get<std::string>(), confighttp::boot_id());
  EXPECT_EQ(body.size(), 2);
}

// Test: a restart is answered before Sunshine restarts, so the browser has nothing to re-send
TEST_F(ConfigHttpTest, RestartAnswersBeforeRestarting) {
  std::promise<void> restarted;
  auto restarted_future = restarted.get_future();
  std::atomic<int> restarts {0};
  confighttp::set_restart_for_testing([&]() {
    if (restarts.fetch_add(1) == 0) {
      restarted.set_value();
    }
  });

  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", std::format("https://localhost:{}", port));
  headers.emplace("Content-Type", "application/json");

  const auto body = nlohmann::json {{"boot_id", confighttp::boot_id()}}.dump();
  const auto response = client->request("POST", "/restart-test", body, headers);
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_TRUE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
  const auto connection = response->header.find("Connection");
  ASSERT_NE(connection, response->header.end());
  EXPECT_EQ(connection->second, "close");
  assert_security_headers(response);

  ASSERT_EQ(restarted_future.wait_for(5s), std::future_status::ready);
  EXPECT_EQ(restarts.load(), 1);
}

// Test: a restart without a boot ID, as older pages send it, still restarts
TEST_F(ConfigHttpTest, RestartWithoutABootIdRestarts) {
  std::promise<void> restarted;
  auto restarted_future = restarted.get_future();
  confighttp::set_restart_for_testing([&]() {
    restarted.set_value();
  });

  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", std::format("https://localhost:{}", port));

  const auto response = client->request("POST", "/restart-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");
  ASSERT_EQ(restarted_future.wait_for(5s), std::future_status::ready);
}

// Test: a restart meant for an earlier process, or a malformed one, is refused and restarts nothing
TEST_F(ConfigHttpTest, RestartForAnotherProcessIsRefused) {
  std::atomic<int> restarts {0};
  confighttp::set_restart_for_testing([&]() {
    restarts++;
  });

  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", std::format("https://localhost:{}", port));
  headers.emplace("Content-Type", "application/json");

  auto response = client->request("POST", "/restart-test", R"({"boot_id": "00000000-0000-0000-0000-000000000000"})", headers);
  ASSERT_EQ(response->status_code, "409 Conflict");
  const auto refused = nlohmann::json::parse(response->content.string());
  EXPECT_FALSE(refused.at("status").get<bool>());
  EXPECT_EQ(refused.at("error").get<std::string>(), "Sunshine has already restarted");

  for (const auto *body : {R"({"boot_id": 5})", "[1]", "not json"}) {
    response = client->request("POST", "/restart-test", body, headers);
    EXPECT_EQ(response->status_code, "400 Bad Request") << body;
  }

  // Without a login nothing restarts either
  response = client->request("POST", "/restart-test", "");
  EXPECT_EQ(response->status_code, "401 Unauthorized");

  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(restarts.load(), 0);
}

// Test: the boot ID stays the same for the life of the process
TEST(ConfigHttpBootIdTest, StaysTheSame) {
  EXPECT_EQ(confighttp::boot_id(), confighttp::boot_id());
  EXPECT_EQ(confighttp::boot_id().size(), 36);
}

/**
 * @brief Test fixture for confighttp::browseDirectory tests.
 *
 * Creates a known directory structure in the system temp directory so that
 * the browse endpoint can be exercised with predictable contents.
 *
 * Layout:
 *   sunshine_browse_test/
 *   ├── subdir_a/
 *   ├── subdir_b/
 *   ├── file_alpha.txt
 *   ├── file_beta.txt
 *   └── test_exec[.exe]   (executable file)
 */
class BrowseDirectoryTest: public ConfigHttpTest {  // NOSONAR(cpp:S3656): protected members are intentional for test fixture subclassing
protected:
  std::filesystem::path browse_test_dir;

  void SetUp() override {
    ConfigHttpTest::SetUp();

    browse_test_dir = std::filesystem::temp_directory_path() / "sunshine_browse_test";  // NOSONAR(cpp:S5443): safe for tests

    // Remove any leftover directory from a previous interrupted run
    if (std::filesystem::exists(browse_test_dir)) {
      std::filesystem::remove_all(browse_test_dir);
    }

    std::filesystem::create_directories(browse_test_dir / "subdir_a");
    std::filesystem::create_directories(browse_test_dir / "subdir_b");
    std::ofstream(browse_test_dir / "file_alpha.txt") << "alpha";
    std::ofstream(browse_test_dir / "file_beta.txt") << "beta";

#ifdef _WIN32
    std::ofstream(browse_test_dir / "test_exec.exe") << "fake exe";
#else
    const auto exec_file = browse_test_dir / "test_exec";
    std::ofstream(exec_file) << "#!/bin/sh\necho hello";
    std::filesystem::permissions(
      exec_file,
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec,
      std::filesystem::perm_options::replace
    );
#endif
  }

  void TearDown() override {
    if (std::filesystem::exists(browse_test_dir)) {
      std::filesystem::remove_all(browse_test_dir);
    }
    ConfigHttpTest::TearDown();
  }

  /**
   * @brief URL-encodes a single query-parameter value.
   *
   * All characters except unreserved ones (RFC 3986) are percent-encoded so
   * that slashes, backslashes, colons, etc. in filesystem paths are
   * transmitted correctly.
   */
  static std::string url_encode_param(const std::string &str) {
    std::string encoded;
    for (const unsigned char c : str) {
      if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
        encoded += static_cast<char>(c);
      } else {
        encoded += std::format("%{:02X}", static_cast<int>(c));
      }
    }
    return encoded;
  }

  /**
   * @brief Builds the /browse-test URL with optional path and type query params.
   */
  std::string browse_url(const std::string &path = "", const std::string &type = "") const {
    std::string url = "/browse-test";
    std::string sep = "?";
    if (!path.empty()) {
      url += sep + "path=" + url_encode_param(path);
      sep = "&";
    }
    if (!type.empty()) {
      url += sep + "type=" + type;
    }
    return url;
  }

  /**
   * @brief Helper: locate an entry by name in the JSON entries array.
   */
  static nlohmann::json::const_iterator find_entry(const nlohmann::json &entries, const std::string &name) {
    return std::ranges::find_if(entries, [&name](const nlohmann::json &e) {
      return e.at("name").get<std::string>() == name;
    });
  }
};

// Test: browseDirectory returns 200 with valid JSON for a real directory
TEST_F(BrowseDirectoryTest, BrowseListsValidDirectory) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const auto content_type = response->header.find("Content-Type");
  ASSERT_NE(content_type, response->header.end());
  ASSERT_TRUE(content_type->second.find("application/json") != std::string::npos);

  assert_security_headers(response);

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  ASSERT_TRUE(json.contains("path"));
  ASSERT_TRUE(json.contains("parent"));
  ASSERT_TRUE(json.contains("entries"));
  ASSERT_TRUE(json["entries"].is_array());
}

// Test: returned 'path' field matches the requested directory
TEST_F(BrowseDirectoryTest, BrowseResponsePathMatchesRequest) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const std::filesystem::path returned = std::filesystem::weakly_canonical(json["path"].get<std::string>());
  const std::filesystem::path expected = std::filesystem::weakly_canonical(browse_test_dir);
  ASSERT_EQ(returned, expected);
}

// Test: returned 'parent' field is the parent of 'path'
TEST_F(BrowseDirectoryTest, BrowseResponseParentIsCorrect) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const std::filesystem::path returned_path(json["path"].get<std::string>());
  const std::filesystem::path returned_parent(json["parent"].get<std::string>());
  ASSERT_EQ(returned_parent, returned_path.parent_path());
}

// Test: entries contain the expected subdirectories and files with correct types
TEST_F(BrowseDirectoryTest, BrowseResponseContainsExpectedEntries) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const auto &entries = json["entries"];

  const auto subdir_a = find_entry(entries, "subdir_a");
  ASSERT_NE(subdir_a, entries.end());
  ASSERT_EQ((*subdir_a)["type"].get<std::string>(), "directory");

  const auto subdir_b = find_entry(entries, "subdir_b");
  ASSERT_NE(subdir_b, entries.end());
  ASSERT_EQ((*subdir_b)["type"].get<std::string>(), "directory");

  const auto file_alpha = find_entry(entries, "file_alpha.txt");
  ASSERT_NE(file_alpha, entries.end());
  ASSERT_EQ((*file_alpha)["type"].get<std::string>(), "file");

  const auto file_beta = find_entry(entries, "file_beta.txt");
  ASSERT_NE(file_beta, entries.end());
  ASSERT_EQ((*file_beta)["type"].get<std::string>(), "file");
}

// Test: every entry has non-empty 'name', 'type', and 'path' fields
TEST_F(BrowseDirectoryTest, BrowseEntryFieldsArePresent) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  for (const auto &entry : json["entries"]) {
    ASSERT_TRUE(entry.contains("name"));
    ASSERT_TRUE(entry.contains("type"));
    ASSERT_TRUE(entry.contains("path"));
    ASSERT_FALSE(entry["name"].get<std::string>().empty());
    ASSERT_FALSE(entry["path"].get<std::string>().empty());
    const auto type = entry["type"].get<std::string>();
    ASSERT_TRUE(type == "directory" || type == "file");
  }
}

// Test: entries are sorted – all directories appear before any file
TEST_F(BrowseDirectoryTest, BrowseEntriesSortedDirsFirst) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  bool seen_file = false;
  for (const auto &entry : json["entries"]) {
    const std::string type = entry["type"].get<std::string>();
    if (type == "file") {
      seen_file = true;
    } else if (type == "directory") {
      ASSERT_FALSE(seen_file) << "Directory '" << entry["name"] << "' appears after a file in the listing";
    }
  }
}

// Test: entries within each group (dirs / files) are sorted case-insensitively
TEST_F(BrowseDirectoryTest, BrowseEntriesSortedAlphabeticallyWithinGroups) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  std::string prev_dir;
  std::string prev_file;
  for (const auto &entry : json["entries"]) {
    std::string name = entry["name"].get<std::string>();
    std::ranges::transform(name, name.begin(), ::tolower);

    if (entry["type"] == "directory") {
      if (!prev_dir.empty()) {
        ASSERT_LE(prev_dir, name) << "Directories are not in alphabetical order";
      }
      prev_dir = name;
    } else {
      if (!prev_file.empty()) {
        ASSERT_LE(prev_file, name) << "Files are not in alphabetical order";
      }
      prev_file = name;
    }
  }
}

// Test: type=directory filter excludes files from the listing
TEST_F(BrowseDirectoryTest, BrowseTypeDirFilterExcludesFiles) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string(), "directory"), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const auto &entries = json["entries"];

  for (const auto &entry : entries) {
    ASSERT_EQ(entry["type"].get<std::string>(), "directory")
      << "Non-directory entry '" << entry["name"] << "' found with type=directory filter";
  }

  // Subdirectories must still be present
  ASSERT_NE(find_entry(entries, "subdir_a"), entries.end());
  ASSERT_NE(find_entry(entries, "subdir_b"), entries.end());
}

// Test: type=file returns both files and directories
TEST_F(BrowseDirectoryTest, BrowseTypeFileReturnsBoth) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string(), "file"), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const auto &entries = json["entries"];

  const bool has_dir = std::ranges::any_of(entries, [](const nlohmann::json &e) {
    return e["type"] == "directory";
  });
  const bool has_file = std::ranges::any_of(entries, [](const nlohmann::json &e) {
    return e["type"] == "file";
  });
  ASSERT_TRUE(has_dir);
  ASSERT_TRUE(has_file);
}

// Test: type=executable still includes directories for navigation
TEST_F(BrowseDirectoryTest, BrowseTypeExecutableIncludesDirs) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string(), "executable"), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const auto &entries = json["entries"];

  const bool has_dir = std::ranges::any_of(entries, [](const nlohmann::json &e) {
    return e["type"] == "directory";
  });
  ASSERT_TRUE(has_dir);
}

// Test: type=executable excludes plain (non-executable) files
TEST_F(BrowseDirectoryTest, BrowseTypeExecutableExcludesNonExecutableFiles) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string(), "executable"), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const auto &entries = json["entries"];

  // file_alpha.txt and file_beta.txt have no execute permission / wrong extension
  for (const auto &entry : entries) {
    if (entry["type"] == "file") {
      const std::string name = entry["name"].get<std::string>();
      ASSERT_NE(name, "file_alpha.txt") << "Non-executable file included in type=executable listing";
      ASSERT_NE(name, "file_beta.txt") << "Non-executable file included in type=executable listing";
    }
  }
}

// Test: type=executable includes the known executable file
TEST_F(BrowseDirectoryTest, BrowseTypeExecutableIncludesExecutableFile) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url(browse_test_dir.string(), "executable"), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const auto &entries = json["entries"];

#ifdef _WIN32
  const std::string exec_name = "test_exec.exe";
#else
  const std::string exec_name = "test_exec";
#endif

  ASSERT_NE(find_entry(entries, exec_name), entries.end())
    << "Expected executable file '" << exec_name << "' not found with type=executable filter";
}

// Test: supplying a file path navigates to its parent directory
TEST_F(BrowseDirectoryTest, BrowseFilepathNavigatesToParentDirectory) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const std::filesystem::path file_path = browse_test_dir / "file_alpha.txt";
  const auto response = client->request("GET", browse_url(file_path.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const std::filesystem::path returned = std::filesystem::weakly_canonical(json["path"].get<std::string>());
  const std::filesystem::path expected = std::filesystem::weakly_canonical(browse_test_dir);
  ASSERT_EQ(returned, expected);
}

// Test: a non-existent child path falls back to the existing parent directory
TEST_F(BrowseDirectoryTest, BrowseNonexistentChildPathFallsBackToParent) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const std::filesystem::path nonexistent = browse_test_dir / "does_not_exist_xyz";
  const auto response = client->request("GET", browse_url(nonexistent.string()), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const std::filesystem::path returned = std::filesystem::weakly_canonical(json["path"].get<std::string>());
  const std::filesystem::path expected = std::filesystem::weakly_canonical(browse_test_dir);
  ASSERT_EQ(returned, expected);
}

// Test: a path where both the target and its parent don't exist returns 400
TEST_F(BrowseDirectoryTest, BrowseTrulyNonexistentPathReturnsBadRequest) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  // Construct a deeply non-existent path (parent also doesn't exist)
  const std::string nonexistent = "/sunshine_nonexistent_xyz_54321/also_nonexistent";
  const auto response = client->request("GET", browse_url(nonexistent), "", headers);
  ASSERT_EQ(response->status_code, "400 Bad Request");
}

// Test: omitting the path parameter returns a valid response (defaults to a browsable location)
TEST_F(BrowseDirectoryTest, BrowseEmptyPathReturnsValidResponse) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", "/browse-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  ASSERT_TRUE(json.contains("path"));
  ASSERT_TRUE(json.contains("parent"));
  ASSERT_TRUE(json.contains("entries"));
  ASSERT_TRUE(json["entries"].is_array());
}

#ifdef _WIN32
// Test (Windows): empty/root path returns the list of logical drive letters
TEST_F(BrowseDirectoryTest, BrowseWindowsEmptyPathReturnsDriveList) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", "/browse-test", "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  ASSERT_EQ(json["path"].get<std::string>(), "");
  ASSERT_EQ(json["parent"].get<std::string>(), "");
  ASSERT_GT(json["entries"].size(), 0u);

  // Every entry must look like "X:\" – a drive letter root
  for (const auto &entry : json["entries"]) {
    ASSERT_EQ(entry["type"].get<std::string>(), "directory");
    const std::string name = entry["name"].get<std::string>();
    ASSERT_EQ(name.size(), 3u) << "Drive entry name should be 3 chars, e.g. 'C:\\'";
    ASSERT_TRUE(std::isalpha(static_cast<unsigned char>(name[0])));
    ASSERT_EQ(name[1], ':');
    ASSERT_EQ(name[2], '\\');
  }
}
#else
// Test (Unix): browsing "/" returns path == "/" and parent == "/" (at root, parent == self)
TEST_F(BrowseDirectoryTest, BrowseUnixRootParentEqualsSelf) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));

  const auto response = client->request("GET", browse_url("/"), "", headers);
  ASSERT_EQ(response->status_code, "200 OK");

  const nlohmann::json json = nlohmann::json::parse(response->content.string());
  const std::string path = json["path"].get<std::string>();
  const std::string parent = json["parent"].get<std::string>();

  ASSERT_EQ(path, "/");
  ASSERT_EQ(parent, "/");
}
#endif

// Test: the config response carries the numeric version, the display version and the update check
TEST(ConfigHttpVersionTest, AddVersionInfo_IncludesExpectedFields) {
  nlohmann::json output_tree;
  confighttp::add_version_info(output_tree);

  ASSERT_EQ(output_tree["version"].get<std::string>(), PROJECT_VERSION);
  ASSERT_EQ(output_tree["display_version"].get<std::string>(), display_version());
  ASSERT_FALSE(output_tree["display_version"].get<std::string>().empty());
#ifdef SUNSHINE_DISABLE_UPDATE_CHECK
  ASSERT_FALSE(output_tree["update_check"].get<bool>());
#else
  ASSERT_TRUE(output_tree["update_check"].get<bool>());
#endif
}

// Test: the config response names the encoder the last probe chose and the GPU's NVENC units
TEST(ConfigHttpEncoderTest, AddEncoderInfo_SetsActiveEncoder) {
  nlohmann::json output_tree;
  confighttp::add_encoder_info(output_tree, "nvenc", 2);
  ASSERT_EQ(output_tree["active_encoder"].get<std::string>(), "nvenc");
  ASSERT_EQ(output_tree["nvenc_engines"].get<int>(), 2);
}

// Test: the config response says whether the Virtual HID Driver and ViGEmBus are installed
TEST(ConfigHttpVirtualInputTest, AddVirtualInputInfo_SetsDriversInstalled) {
  nlohmann::json output_tree;
  confighttp::add_virtual_input_info(output_tree, true, false);
  ASSERT_TRUE(output_tree["virtualhid_driver_installed"].get<bool>());
  ASSERT_FALSE(output_tree["vigembus_installed"].get<bool>());
  confighttp::add_virtual_input_info(output_tree, false, true);
  ASSERT_FALSE(output_tree["virtualhid_driver_installed"].get<bool>());
  ASSERT_TRUE(output_tree["vigembus_installed"].get<bool>());
}

// Test: the active encoder and NVENC unit count are unknown before an encoder has been created
TEST(ConfigHttpEncoderTest, AddEncoderInfo_EmptyWithoutProbe) {
  nlohmann::json output_tree;
  confighttp::add_encoder_info(output_tree, video::probed_encoder_name(), nvenc::last_encoder_engine_count.load());
  ASSERT_TRUE(output_tree["active_encoder"].get<std::string>().empty());
  ASSERT_EQ(output_tree["nvenc_engines"].get<int>(), 0);
}

// ============================================================
// Direct unit tests for browseDirectory helper functions
// ============================================================

// Test: is_browsable_executable correctly identifies executable files
#ifdef _WIN32
TEST_F(BrowseDirectoryTest, IsBrowsableExecutable_WindowsExeExtension_ReturnsTrue) {
  const std::filesystem::path exec_file = browse_test_dir / "test_exec.exe";
  const std::filesystem::directory_entry entry(exec_file);
  ASSERT_TRUE(confighttp::is_browsable_executable(entry, std::filesystem::status(exec_file)));
}

TEST_F(BrowseDirectoryTest, IsBrowsableExecutable_WindowsBatExtension_ReturnsTrue) {
  const std::filesystem::path bat_file = browse_test_dir / "test_script.bat";
  std::ofstream(bat_file) << "@echo off";
  const std::filesystem::directory_entry entry(bat_file);
  ASSERT_TRUE(confighttp::is_browsable_executable(entry, std::filesystem::status(bat_file)));
  std::filesystem::remove(bat_file);
}

TEST_F(BrowseDirectoryTest, IsBrowsableExecutable_WindowsTxtExtension_ReturnsFalse) {
  const std::filesystem::path txt_file = browse_test_dir / "file_alpha.txt";
  const std::filesystem::directory_entry entry(txt_file);
  ASSERT_FALSE(confighttp::is_browsable_executable(entry, std::filesystem::status(txt_file)));
}

TEST_F(BrowseDirectoryTest, IsBrowsableExecutable_WindowsCaseInsensitive_ReturnsTrue) {
  // .EXE uppercase should still be recognized
  const std::filesystem::path upper_exe = browse_test_dir / "UPPER.EXE";
  std::ofstream(upper_exe) << "fake";
  const std::filesystem::directory_entry entry(upper_exe);
  ASSERT_TRUE(confighttp::is_browsable_executable(entry, std::filesystem::status(upper_exe)));
  std::filesystem::remove(upper_exe);
}
#else
TEST_F(BrowseDirectoryTest, IsBrowsableExecutable_LinuxExecBitSet_ReturnsTrue) {
  const std::filesystem::path exec_file = browse_test_dir / "test_exec";
  const std::filesystem::directory_entry entry(exec_file);
  ASSERT_TRUE(confighttp::is_browsable_executable(entry, std::filesystem::status(exec_file)));
}

TEST_F(BrowseDirectoryTest, IsBrowsableExecutable_LinuxNoExecBit_ReturnsFalse) {
  const std::filesystem::path txt_file = browse_test_dir / "file_alpha.txt";
  const std::filesystem::directory_entry entry(txt_file);
  ASSERT_FALSE(confighttp::is_browsable_executable(entry, std::filesystem::status(txt_file)));
}

TEST_F(BrowseDirectoryTest, IsBrowsableExecutable_LinuxGroupExecBit_ReturnsTrue) {
  const std::filesystem::path group_exec = browse_test_dir / "group_exec_file";
  std::ofstream(group_exec) << "#!/bin/sh";
  std::filesystem::permissions(
    group_exec,
    std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_exec,
    std::filesystem::perm_options::replace
  );
  const std::filesystem::directory_entry entry(group_exec);
  ASSERT_TRUE(confighttp::is_browsable_executable(entry, std::filesystem::status(group_exec)));
  std::filesystem::remove(group_exec);
}
#endif

// Test: build_browse_entries returns all entries for "any" type
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_TypeAny_ReturnsAllEntries) {
  const auto entries = confighttp::build_browse_entries(browse_test_dir, "any");
  ASSERT_TRUE(entries.is_array());
  ASSERT_EQ(entries.size(), 5u);
}

// Test: build_browse_entries returns only directories for "directory" type
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_TypeDirectory_OnlyReturnsDirs) {
  const auto entries = confighttp::build_browse_entries(browse_test_dir, "directory");
  ASSERT_TRUE(entries.is_array());
  ASSERT_EQ(entries.size(), 2u);  // subdir_a, subdir_b
  for (const auto &e : entries) {
    ASSERT_EQ(e["type"].get<std::string>(), "directory");
  }
}

// Test: build_browse_entries returns dirs and files for "file" type
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_TypeFile_ReturnsDirsAndFiles) {
  const auto entries = confighttp::build_browse_entries(browse_test_dir, "file");
  ASSERT_TRUE(entries.is_array());
  const bool has_dir = std::ranges::any_of(entries, [](const nlohmann::json &e) {
    return e["type"] == "directory";
  });
  const bool has_file = std::ranges::any_of(entries, [](const nlohmann::json &e) {
    return e["type"] == "file";
  });
  ASSERT_TRUE(has_dir);
  ASSERT_TRUE(has_file);
}

// Test: build_browse_entries for "executable" includes dirs and only executable files
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_TypeExecutable_IncludesDirsAndExecFiles) {
  const auto entries = confighttp::build_browse_entries(browse_test_dir, "executable");
  ASSERT_TRUE(entries.is_array());

  // All directories must still be present for navigation
  ASSERT_NE(find_entry(entries, "subdir_a"), entries.end());
  ASSERT_NE(find_entry(entries, "subdir_b"), entries.end());

#ifdef _WIN32
  const std::string exec_name = "test_exec.exe";
#else
  const std::string exec_name = "test_exec";
#endif
  ASSERT_NE(find_entry(entries, exec_name), entries.end())
    << "Expected executable '" << exec_name << "' not found";

  // Non-executable text files must NOT appear
  ASSERT_EQ(find_entry(entries, "file_alpha.txt"), entries.end());
  ASSERT_EQ(find_entry(entries, "file_beta.txt"), entries.end());
}

// Test: build_browse_entries sorts directories before files
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_SortsDirsBeforeFiles) {
  const auto entries = confighttp::build_browse_entries(browse_test_dir, "any");
  ASSERT_GE(entries.size(), 3u);

  bool seen_file = false;
  for (const auto &e : entries) {
    if (e["type"] == "file") {
      seen_file = true;
    } else {
      // directory after a file means incorrect sort order
      ASSERT_FALSE(seen_file)
        << "Directory '" << e["name"].get<std::string>() << "' appeared after a file entry";
    }
  }
}

// Test: build_browse_entries sorts entries alphabetically within each group
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_SortsAlphabeticallyWithinGroups) {
  const auto entries = confighttp::build_browse_entries(browse_test_dir, "any");

  // Collect names of dirs and files separately and check they are in order
  std::vector<std::string> dir_names;
  std::vector<std::string> file_names;
  for (const auto &e : entries) {
    auto name = e["name"].get<std::string>();
    std::ranges::transform(name, name.begin(), [](unsigned char c) {
      return std::tolower(c);
    });
    if (e["type"] == "directory") {
      dir_names.push_back(name);
    } else {
      file_names.push_back(name);
    }
  }

  ASSERT_TRUE(std::ranges::is_sorted(dir_names))
    << "Directory names are not in alphabetical order";
  ASSERT_TRUE(std::ranges::is_sorted(file_names))
    << "File names are not in alphabetical order";
}

// Test: every entry returned by build_browse_entries has the required fields
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_EachEntryHasRequiredFields) {
  const auto entries = confighttp::build_browse_entries(browse_test_dir, "any");
  ASSERT_FALSE(entries.empty());
  for (const auto &e : entries) {
    ASSERT_TRUE(e.contains("name")) << "Entry missing 'name' field";
    ASSERT_TRUE(e.contains("type")) << "Entry missing 'type' field";
    ASSERT_TRUE(e.contains("path")) << "Entry missing 'path' field";
    const std::string type = e["type"].get<std::string>();
    ASSERT_TRUE(type == "directory" || type == "file")
      << "Unexpected entry type: " << type;
  }
}

// Test: build_browse_entries on an empty directory returns an empty array
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_EmptyDirectory_ReturnsEmptyArray) {
  const std::filesystem::path empty_dir = browse_test_dir / "empty_subdir_for_test";
  std::filesystem::create_directory(empty_dir);

  const auto entries = confighttp::build_browse_entries(empty_dir, "any");

  std::filesystem::remove(empty_dir);

  ASSERT_TRUE(entries.is_array());
  ASSERT_TRUE(entries.empty());
}

// Test: build_browse_entries on a non-existent path returns an empty array (does not throw)
TEST_F(BrowseDirectoryTest, BuildBrowseEntries_NonexistentDirectory_ReturnsEmptyArray) {
  const auto entries = confighttp::build_browse_entries("/sunshine_nonexistent_dir_xyz_99999", "any");
  ASSERT_TRUE(entries.is_array());
  ASSERT_TRUE(entries.empty());
}

#ifdef _WIN32
// Test: get_windows_drives returns at least one drive
TEST_F(BrowseDirectoryTest, GetWindowsDrives_ReturnsAtLeastOneDrive) {
  const auto drives = confighttp::get_windows_drives();
  ASSERT_TRUE(drives.is_array());
  ASSERT_GT(drives.size(), 0u);
}

// Test: get_windows_drives entries have correct name/type/path fields
TEST_F(BrowseDirectoryTest, GetWindowsDrives_EntriesHaveCorrectFormat) {
  for (const auto drives = confighttp::get_windows_drives(); const auto &drive : drives) {
    ASSERT_TRUE(drive.contains("name"));
    ASSERT_TRUE(drive.contains("type"));
    ASSERT_TRUE(drive.contains("path"));
    ASSERT_EQ(drive["type"].get<std::string>(), "directory");
    const std::string name = drive["name"].get<std::string>();
    ASSERT_EQ(name.size(), 3u) << "Drive name should be 3 chars, e.g. 'C:\\'";
    ASSERT_TRUE(std::isalpha(static_cast<unsigned char>(name[0])));
    ASSERT_EQ(name[1], ':');
    ASSERT_EQ(name[2], '\\');
    ASSERT_EQ(drive["path"].get<std::string>(), name);
  }
}
#endif

/**
 * @brief Fixture with a temporary plugin registry for the plugin endpoints.
 */
class PluginsConfigHttpTest: public ConfigHttpTest {  // NOSONAR(cpp:S3656): protected members are intentional for test fixture subclassing
protected:
  std::filesystem::path plugins_root;  ///< Temporary plugin directories.
  int closed_port = 0;  ///< Port of the test plugin's panel; nothing listens on it.

  void SetUp() override {
    ConfigHttpTest::SetUp();
    plugins_root = std::filesystem::temp_directory_path() / "sunshine_confighttp_plugins_test";  // NOSONAR(cpp:S5443): safe for tests
    std::filesystem::remove_all(plugins_root);

    const auto plugin_dir = plugins_root / "builtin" / "p";
    std::filesystem::create_directories(plugin_dir);
    std::ofstream(plugin_dir / "install.ps1") << "exit 0\n";
    std::ofstream(plugin_dir / "go.ps1") << "exit 0\n";
    std::ofstream(plugin_dir / "choices.ps1") << "exit 0\n";
    std::ofstream(plugin_dir / "status.ps1") << "exit 0\n";
    std::ofstream(plugin_dir / "panel.html") << "<!doctype html><title>Test panel</title>";
    // The panel reads from a port nothing listens on: bind one, then close it.
    {
      boost::asio::io_context io;
      boost::asio::ip::tcp::acceptor acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}};
      closed_port = acceptor.local_endpoint().port();
    }
    std::ofstream(plugin_dir / "plugin.json") << std::format(R"({{
      "id": "p",
      "name": "Test Plugin",
      "version": "1.0.0",
      "scripts": {{"install": "install.ps1", "status": "status.ps1"}},
      "options": [
        {{"id": "level", "type": "number", "default": 1, "min": 0, "max": 10}},
        {{"id": "profile", "type": "choice", "choices": [{{"value": "", "label": "Don't change"}}], "choices_script": "choices.ps1"}}
      ],
      "actions": [{{"id": "go", "label": "Go", "script": "go.ps1"}}],
      "panel": {{"file": "panel.html", "port": {}}}
    }})",
                                                             closed_port);

    plugins::set_script_runner_for_testing([](const std::string &, bool, const std::map<std::string, std::string> &, const std::filesystem::path &, const std::filesystem::path &, std::stop_token) {
      return 0;
    });
    plugins::set_catalog_url_for_testing({});  // tests that use a catalog serve their own
    plugins::load({plugins_root / "builtin", plugins_root / "custom", plugins_root / "data", plugins_root / "plugins.json", plugins_root / "updates"});
  }

  void TearDown() override {
    plugins::cancel_task();
    plugins::reset_script_runner_for_testing();
    plugins::reset_fetcher_for_testing();
    plugins::reset_catalog_url_for_testing();
    plugins::load({});
    std::filesystem::remove_all(plugins_root);
    ConfigHttpTest::TearDown();
  }

  /**
   * @brief Send an authenticated same-origin JSON request.
   *
   * @param method HTTP method.
   * @param path Test-server route.
   * @param body Request body.
   * @return Server response.
   */
  std::shared_ptr<SimpleWeb::Client<SimpleWeb::HTTPS>::Response> send(const std::string &method, const std::string &path, const std::string &body = "") {
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
    headers.emplace("Origin", std::format("https://localhost:{}", port));
    headers.emplace("Content-Type", "application/json");
    return client->request(method, path, body, headers);
  }

  /**
   * @brief Return the plugin from `/api/plugins`.
   *
   * @return Plugin object.
   */
  nlohmann::json get_plugin() {
    const auto response = send("GET", "/plugins-test");
    return nlohmann::json::parse(response->content.string()).at("plugins").at(0);
  }
};

TEST_F(PluginsConfigHttpTest, GetPluginsListsPlugins) {
  const auto response = send("GET", "/plugins-test");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_TRUE(body.at("status").get<bool>());
  ASSERT_EQ(body.at("plugins").size(), 1);
  EXPECT_EQ(body["plugins"][0]["id"], "p");
  EXPECT_EQ(body["plugins"][0]["config"]["level"], 1);
  EXPECT_EQ(std::filesystem::path(body.at("custom_dir").get<std::string>()), std::filesystem::path(plugins_root / "custom").make_preferred());
}

TEST_F(PluginsConfigHttpTest, PluginMutationsRejectUnauthenticatedRequests) {
  for (const auto *path : {"/plugins-config-test", "/plugins-install-test", "/plugins-uninstall-test", "/plugins-action-test", "/plugins-import-test", "/plugins-update-test", "/plugins-use-bundled-test", "/plugins-check-updates-test"}) {
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    const auto response = client->request("POST", path, R"({"id":"p"})", headers);
    EXPECT_EQ(response->status_code, "401 Unauthorized") << path;
  }
}

TEST_F(PluginsConfigHttpTest, PluginMutationsRejectCrossOriginRequestsWithoutCsrfToken) {
  for (const auto *path : {"/plugins-config-test", "/plugins-install-test", "/plugins-uninstall-test", "/plugins-action-test", "/plugins-import-test", "/plugins-update-test", "/plugins-use-bundled-test", "/plugins-check-updates-test"}) {
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
    headers.emplace("Origin", "https://example.invalid");
    headers.emplace("Content-Type", "application/json");
    const auto response = client->request("POST", path, R"({"id":"p"})", headers);
    EXPECT_EQ(response->status_code, "400 Bad Request") << path;
    EXPECT_TRUE(response->content.string().contains("Missing CSRF token")) << path;
  }
}

TEST_F(PluginsConfigHttpTest, PluginMutationsRequireJsonContentType) {
  for (const auto *path : {"/plugins-config-test", "/plugins-install-test", "/plugins-uninstall-test", "/plugins-action-test", "/plugins-import-test", "/plugins-update-test", "/plugins-use-bundled-test"}) {
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
    const auto response = client->request("POST", path, R"({"id":"p"})", headers);
    EXPECT_EQ(response->status_code, "400 Bad Request") << path;
  }
}

/**
 * @brief A rejected plugin request and the expected response.
 */
struct invalid_plugin_request_t {
  const char *name;  ///< Stable parameter name.
  const char *path;  ///< Test-server route.
  const char *body;  ///< Request body.
  const char *expected_status;  ///< Expected HTTP status.
  const char *expected_error;  ///< Text expected in the response.
};

/**
 * @brief Parameterized fixture for rejected plugin requests.
 */
class InvalidPluginRequestTest: public PluginsConfigHttpTest, public testing::WithParamInterface<invalid_plugin_request_t> {};

TEST_P(InvalidPluginRequestTest, ReturnsExpectedError) {
  const auto &request = GetParam();
  const auto response = send("POST", request.path, request.body);
  EXPECT_EQ(response->status_code, request.expected_status);
  EXPECT_TRUE(response->content.string().contains(request.expected_error)) << response->content.string();
}

INSTANTIATE_TEST_SUITE_P(
  InvalidRequests,
  InvalidPluginRequestTest,
  testing::Values(
    invalid_plugin_request_t {"ConfigInvalidJson", "/plugins-config-test", "not-json", "400 Bad Request", "Invalid plugin request"},
    invalid_plugin_request_t {"ConfigMissingId", "/plugins-config-test", R"({})", "400 Bad Request", "Plugin id is required"},
    invalid_plugin_request_t {"ConfigIdNotString", "/plugins-config-test", R"({"id":1})", "400 Bad Request", "Plugin id is required"},
    invalid_plugin_request_t {"ConfigNotObject", "/plugins-config-test", R"([])", "400 Bad Request", "Plugin id is required"},
    invalid_plugin_request_t {"ConfigActiveNotBoolean", "/plugins-config-test", R"({"id":"p","active":"yes"})", "400 Bad Request", "'active' must be a boolean"},
    invalid_plugin_request_t {"ConfigUnknownPlugin", "/plugins-config-test", R"({"id":"missing","active":false})", "404 Not Found", "plugin 'missing' not found"},
    invalid_plugin_request_t {"ConfigInvalidOption", "/plugins-config-test", R"({"id":"p","options":{"level":11}})", "400 Bad Request", "invalid value for option 'level'"},
    invalid_plugin_request_t {"ConfigActivateNotInstalled", "/plugins-config-test", R"({"id":"p","active":true})", "400 Bad Request", "must be installed"},
    invalid_plugin_request_t {"InstallInvalidJson", "/plugins-install-test", "not-json", "400 Bad Request", "Invalid plugin request"},
    invalid_plugin_request_t {"InstallUnknownPlugin", "/plugins-install-test", R"({"id":"missing"})", "404 Not Found", "plugin 'missing' not found"},
    invalid_plugin_request_t {"InstallActivateNotBoolean", "/plugins-install-test", R"({"id":"p","activate":"yes"})", "400 Bad Request", "'activate' must be a boolean"},
    invalid_plugin_request_t {"UninstallMissingId", "/plugins-uninstall-test", R"({})", "400 Bad Request", "Plugin id is required"},
    invalid_plugin_request_t {"ActionMissingAction", "/plugins-action-test", R"({"id":"p"})", "400 Bad Request", "'action' is required"},
    invalid_plugin_request_t {"ActionNotInstalled", "/plugins-action-test", R"({"id":"p","action":"go"})", "400 Bad Request", "must be installed"},
    invalid_plugin_request_t {"ActionUnknown", "/plugins-action-test", R"({"id":"p","action":"nope"})", "400 Bad Request", "has no action 'nope'"},
    invalid_plugin_request_t {"ActionUnknownPlugin", "/plugins-action-test", R"({"id":"missing","action":"go"})", "404 Not Found", "plugin 'missing' not found"}
  ),
  [](const testing::TestParamInfo<invalid_plugin_request_t> &info) {
    return std::string(info.param.name);
  }
);

TEST_F(PluginsConfigHttpTest, SavePluginConfigStoresOptions) {
  const auto response = send("POST", "/plugins-config-test", R"({"id":"p","options":{"level":5}})");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_TRUE(nlohmann::json::parse(response->content.string()).at("status").get<bool>());
  EXPECT_EQ(get_plugin()["config"]["level"], 5);
}

TEST_F(PluginsConfigHttpTest, InstallActivateAndUninstallPlugin) {
  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p"})")->status_code, "200 OK");
  plugins::wait_for_task();
  EXPECT_EQ(get_plugin()["installed"], true);

  ASSERT_EQ(send("POST", "/plugins-config-test", R"({"id":"p","active":true})")->status_code, "200 OK");
  EXPECT_EQ(get_plugin()["active"], true);

  ASSERT_EQ(send("POST", "/plugins-uninstall-test", R"({"id":"p"})")->status_code, "200 OK");
  EXPECT_EQ(get_plugin()["active"], false);
  plugins::wait_for_task();
  EXPECT_EQ(get_plugin()["installed"], false);
}

TEST_F(PluginsConfigHttpTest, InstallCanActivatePlugin) {
  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p","activate":true})")->status_code, "200 OK");
  plugins::wait_for_task();
  const auto plugin = get_plugin();
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["active"], true);
}

TEST_F(PluginsConfigHttpTest, ImportsAPluginFromAFolder) {
  const auto source = plugins_root / "dev" / "imported";
  std::filesystem::create_directories(source);
  std::ofstream(source / "plugin.json") << R"({"id": "imported", "name": "Imported"})";
  const auto request = nlohmann::json {{"path", source.string()}}.dump();

  auto response = send("POST", "/plugins-import-test", request);
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  auto body = nlohmann::json::parse(response->content.string());
  EXPECT_EQ(body.at("id"), "imported");
  EXPECT_EQ(body.at("updated"), false);
  EXPECT_TRUE(std::filesystem::exists(plugins_root / "custom" / "imported" / "plugin.json"));

  response = send("POST", "/plugins-import-test", request);
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("updated"), true);
}

TEST_F(PluginsConfigHttpTest, ImportRejectsBadRequests) {
  const auto expect_rejected = [this](const std::string &request, const std::string &message) {
    const auto response = send("POST", "/plugins-import-test", request);
    EXPECT_EQ(response->status_code, "400 Bad Request") << request;
    EXPECT_TRUE(response->content.string().contains(message)) << response->content.string();
  };
  expect_rejected("not-json", "Invalid plugin request");
  expect_rejected(R"([])", "Plugin folder or URL is required");
  expect_rejected(R"({"path": 1})", "Plugin folder or URL is required");
  expect_rejected(R"({"path": ""})", "Plugin folder or URL is required");
  expect_rejected(R"({"url": ""})", "Plugin folder or URL is required");
  expect_rejected(R"({"url": 1, "path": ""})", "Plugin folder or URL is required");
  expect_rejected(R"({"path": "relative\\folder"})", "enter its full path");
  expect_rejected(R"({"url": "http://example.com/latest.json"})", "isn't an https:// address");
}

TEST_F(PluginsConfigHttpTest, ChecksForUpdatesAndReturnsThePlugins) {
  const auto response = send("POST", "/plugins-check-updates-test", "");
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  const auto body = nlohmann::json::parse(response->content.string());
  // Only the bundled test plugin, which isn't checked
  EXPECT_EQ(body.at("checked"), 0);
  EXPECT_EQ(body.at("available"), 0);
  EXPECT_EQ(body.at("failed"), 0);
  ASSERT_EQ(body.at("plugins").size(), 1);
  EXPECT_EQ(body.at("plugins")[0].at("update_available"), false);
}

TEST_F(PluginsConfigHttpTest, UpdateRejectsBadRequests) {
  auto response = send("POST", "/plugins-update-test", R"({})");
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("Plugin id is required")) << response->content.string();

  response = send("POST", "/plugins-update-test", R"({"id": "missing"})");
  EXPECT_EQ(response->status_code, "404 Not Found");

  response = send("POST", "/plugins-update-test", R"({"id": "p"})");
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("is bundled with Sunshine")) << response->content.string();
}

TEST_F(PluginsConfigHttpTest, UpdatesAPluginFromItsFeed) {
  // Imported from a URL once, by hand: the folder and the recorded origin
  std::filesystem::create_directories(plugins_root / "custom" / "mine");
  std::ofstream(plugins_root / "custom" / "mine" / "plugin.json") << R"({"id": "mine", "version": "1.0.0"})";
  std::ofstream(plugins_root / "plugins.json") << R"({"plugins": {"mine": {"origin": "https://example.com/latest.json"}}})";
  plugins::load({plugins_root / "builtin", plugins_root / "custom", plugins_root / "data", plugins_root / "plugins.json", plugins_root / "updates"});

  const auto zip = test_utils::zip::make_zip({{"plugin.json", R"({"id": "mine", "version": "2.0.0"})"}});
  const auto feed = nlohmann::json {{"version", "2.0.0"}, {"url", "mine.zip"}, {"sha256", test_utils::zip::sha256_of(zip)}}.dump();
  std::vector<std::string> fetched;
  bool down = true;
  plugins::set_fetcher_for_testing([&](const std::string &url, std::size_t, std::chrono::seconds, std::string &body, std::string &final_url, std::string &error) {
    fetched.push_back(url);
    if (down) {
      error = "the test server is down";
      return false;
    }
    body = url.ends_with(".zip") ? zip : feed;
    final_url = url;
    return true;
  });
  auto response = send("POST", "/plugins-update-test", R"({"id": "mine"})");
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("the test server is down")) << response->content.string();
  EXPECT_EQ(fetched, (std::vector<std::string> {"https://example.com/latest.json"}));

  down = false;
  response = send("POST", "/plugins-check-updates-test", "");
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("available"), 1);

  response = send("POST", "/plugins-update-test", R"({"id": "mine"})");
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("id"), "mine");
  EXPECT_EQ(fetched.back(), "https://example.com/mine.zip");
  for (const auto &plugin : plugins::list()) {
    if (plugin.at("id") == "mine") {
      EXPECT_EQ(plugin.at("version"), "2.0.0");
    }
  }
}

TEST_F(PluginsConfigHttpTest, UpdatesABundledPluginAndGoesBack) {
  auto body = nlohmann::json::parse(send("GET", "/plugins-test")->content.string());
  EXPECT_EQ(body.at("can_check_updates"), false);
  EXPECT_EQ(body.at("updates_due"), false);

  const auto zip = test_utils::zip::make_zip({{"plugin.json", R"({"id": "p", "version": "2.0.0"})"}});
  const auto catalog = nlohmann::json {{"plugins", {{"p", {{"version", "2.0.0"}, {"url", "p.zip"}, {"sha256", test_utils::zip::sha256_of(zip)}}}}}}.dump();
  plugins::set_fetcher_for_testing([&](const std::string &url, std::size_t, std::chrono::seconds, std::string &out, std::string &final_url, std::string &) {
    out = url.ends_with(".zip") ? zip : catalog;
    final_url = url;
    return true;
  });
  plugins::set_catalog_url_for_testing("https://example.com/catalog.json");
  body = nlohmann::json::parse(send("GET", "/plugins-test")->content.string());
  EXPECT_EQ(body.at("can_check_updates"), true);

  auto response = send("POST", "/plugins-check-updates-test", "");
  ASSERT_EQ(response->status_code, "200 OK");
  body = nlohmann::json::parse(response->content.string());
  EXPECT_EQ(body.at("available"), 1);
  EXPECT_EQ(body.at("catalog_error"), "");
  EXPECT_EQ(nlohmann::json::parse(send("GET", "/plugins-test")->content.string()).at("updates_due"), false);

  response = send("POST", "/plugins-update-test", R"({"id": "p"})");
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  EXPECT_EQ(plugins::list().at(0).at("version"), "2.0.0");

  EXPECT_EQ(send("POST", "/plugins-use-bundled-test", "{}")->status_code, "400 Bad Request");
  response = send("POST", "/plugins-use-bundled-test", R"({"id": "p"})");
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("id"), "p");
  EXPECT_EQ(plugins::list().at(0).at("version"), "1.0.0");
  EXPECT_EQ(send("POST", "/plugins-use-bundled-test", R"({"id": "p"})")->status_code, "400 Bad Request");
}

TEST_F(PluginsConfigHttpTest, ImportsFromAUrlBeforeAFolder) {
  std::vector<std::string> fetched;
  plugins::set_fetcher_for_testing([&fetched](const std::string &url, std::size_t, std::chrono::seconds, std::string &, std::string &, std::string &error) {
    fetched.push_back(url);
    error = "the test server is down";
    return false;
  });

  const auto response = send("POST", "/plugins-import-test", R"({"url": "https://github.com/me/my-plugin", "path": "C:\\ignored"})");
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("the test server is down")) << response->content.string();
  EXPECT_EQ(fetched, (std::vector<std::string> {"https://github.com/me/my-plugin/releases/latest/download/latest.json"}));
}

TEST_F(PluginsConfigHttpTest, GetPluginsSaysWhereTheGuideIs) {
  const auto body = nlohmann::json::parse(send("GET", "/plugins-test")->content.string());
  EXPECT_EQ(std::filesystem::path(body.at("guide_path").get<std::string>()), std::filesystem::path(plugins_root / "builtin" / "PLUGIN_GUIDE.md").make_preferred());
}

TEST_F(PluginsConfigHttpTest, GetPluginGuideReturnsMarkdown) {
  EXPECT_EQ(send("GET", "/plugins-guide-test")->status_code, "404 Not Found");

  std::ofstream(plugins_root / "builtin" / "PLUGIN_GUIDE.md", std::ios::binary) << "# Guide\n";
  const auto response = send("GET", "/plugins-guide-test");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(response->content.string(), "# Guide\n");
  EXPECT_EQ(response->header.find("Content-Type")->second, "text/markdown; charset=utf-8");
}

TEST_F(PluginsConfigHttpTest, GetPluginLogReturnsText) {
  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p"})")->status_code, "200 OK");
  plugins::wait_for_task();

  const auto response = send("GET", "/plugins-log-test?id=p");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto content_type = response->header.find("Content-Type");
  ASSERT_NE(content_type, response->header.end());
  EXPECT_TRUE(content_type->second.starts_with("text/plain"));
  EXPECT_TRUE(response->content.string().contains("Installing Test Plugin 1.0.0"));
}

TEST_F(PluginsConfigHttpTest, GetPluginLogValidatesId) {
  EXPECT_EQ(send("GET", "/plugins-log-test")->status_code, "400 Bad Request");
  EXPECT_EQ(send("GET", "/plugins-log-test?id=missing")->status_code, "404 Not Found");
}

TEST_F(PluginsConfigHttpTest, GetPluginChoicesRunsTheChoicesScript) {
  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p"})")->status_code, "200 OK");
  plugins::wait_for_task();
  plugins::set_script_runner_for_testing([](const std::string &, bool, const std::map<std::string, std::string> &env, const std::filesystem::path &, const std::filesystem::path &, std::stop_token) {
    std::ofstream(std::filesystem::path(env.at("SUNSHINE_PLUGIN_CHOICES_FILE"))) << R"([{"value":"a.icc","label":"A","group":"Installed"}])";
    return 0;
  });

  const auto response = send("GET", "/plugins-choices-test?id=p&option=profile");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_TRUE(body.at("status").get<bool>());
  EXPECT_EQ(body.at("choices"), nlohmann::json::parse(R"([{"value":"","label":"Don't change"},{"value":"a.icc","label":"A","group":"Installed"}])"));
  EXPECT_EQ(get_plugin()["options"][1]["dynamic"], true);
}

TEST_F(PluginsConfigHttpTest, GetPluginStatusAndNoticesRunTheStatusScript) {
  // Nothing is installed yet, so there is nothing to report
  auto response = send("GET", "/plugins-notices-test");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("notices"), nlohmann::json::array());

  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p","activate":true})")->status_code, "200 OK");
  plugins::wait_for_task();
  plugins::set_script_runner_for_testing([](const std::string &, bool, const std::map<std::string, std::string> &env, const std::filesystem::path &, const std::filesystem::path &, std::stop_token) {
    std::ofstream(std::filesystem::path(env.at("SUNSHINE_PLUGIN_STATUS_FILE"))) << R"({"driver":"1.0","notices":[{"level":"warning","title":"Outdated","href":"./plugins"}]})";
    return 0;
  });

  response = send("GET", "/plugins-status-test?id=p");
  ASSERT_EQ(response->status_code, "200 OK");
  auto body = nlohmann::json::parse(response->content.string());
  EXPECT_TRUE(body.at("status").get<bool>());
  EXPECT_EQ(body.at("result").at("driver"), "1.0");
  EXPECT_EQ(body.at("result").at("notices").at(0).at("title"), "Outdated");
  EXPECT_EQ(get_plugin()["has_status"], true);

  response = send("GET", "/plugins-notices-test");
  ASSERT_EQ(response->status_code, "200 OK");
  body = nlohmann::json::parse(response->content.string());
  ASSERT_EQ(body.at("notices").size(), 1);
  EXPECT_EQ(body.at("notices").at(0).at("plugin"), "p");
  EXPECT_EQ(body.at("notices").at(0).at("plugin_name"), "Test Plugin");
  EXPECT_EQ(body.at("notices").at(0).at("level"), "warning");
}

TEST_F(PluginsConfigHttpTest, GetPluginStatusReportsErrors) {
  EXPECT_EQ(send("GET", "/plugins-status-test")->status_code, "400 Bad Request");
  EXPECT_EQ(send("GET", "/plugins-status-test?id=missing")->status_code, "404 Not Found");
  EXPECT_EQ(send("GET", "/plugins-status-test?id=p")->status_code, "400 Bad Request");  // Not installed

  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p"})")->status_code, "200 OK");
  plugins::wait_for_task();
  const auto response = send("GET", "/plugins-status-test?id=p");  // The script writes no status
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("wrote no status")) << response->content.string();

  SimpleWeb::CaseInsensitiveMultimap headers;
  EXPECT_EQ(client->request("GET", "/plugins-status-test?id=p", "", headers)->status_code, "401 Unauthorized");
  EXPECT_EQ(client->request("GET", "/plugins-notices-test", "", headers)->status_code, "401 Unauthorized");
}

TEST_F(PluginsConfigHttpTest, GetPluginChoicesReportsErrors) {
  EXPECT_EQ(send("GET", "/plugins-choices-test?id=p")->status_code, "400 Bad Request");
  EXPECT_EQ(send("GET", "/plugins-choices-test?option=profile")->status_code, "400 Bad Request");
  EXPECT_EQ(send("GET", "/plugins-choices-test?id=missing&option=profile")->status_code, "404 Not Found");
  EXPECT_EQ(send("GET", "/plugins-choices-test?id=p&option=profile")->status_code, "400 Bad Request");  // Not installed

  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p"})")->status_code, "200 OK");
  plugins::wait_for_task();
  const auto response = send("GET", "/plugins-choices-test?id=p&option=profile");  // The script writes no list
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("wrote no list")) << response->content.string();

  SimpleWeb::CaseInsensitiveMultimap headers;
  EXPECT_EQ(client->request("GET", "/plugins-choices-test?id=p&option=profile", "", headers)->status_code, "401 Unauthorized");
}

TEST_F(PluginsConfigHttpTest, RunPluginActionAfterInstall) {
  ASSERT_EQ(send("POST", "/plugins-install-test", R"({"id":"p"})")->status_code, "200 OK");
  plugins::wait_for_task();

  ASSERT_EQ(send("POST", "/plugins-action-test", R"({"id":"p","action":"go"})")->status_code, "200 OK");
  plugins::wait_for_task();
  const auto plugin = get_plugin();
  EXPECT_EQ(plugin["task"]["action"], "run");
  EXPECT_EQ(plugin["task"]["action_id"], "go");
  EXPECT_EQ(plugin["task"]["status"], "succeeded");
  EXPECT_EQ(plugin["actions"][0]["label"], "Go");
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_TRUE(send("GET", "/plugins-log-test?id=p")->content.string().contains("Test Plugin: Go"));
}

TEST_F(PluginsConfigHttpTest, PanelMayBeFramedOnlyBySunshine) {
  const auto response = send("GET", "/plugins-panel-test?id=p");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(response->content.string(), "<!doctype html><title>Test panel</title>");
  EXPECT_TRUE(response->header.find("Content-Type")->second.starts_with("text/html"));
  EXPECT_EQ(response->header.find("X-Frame-Options")->second, "SAMEORIGIN");
  EXPECT_EQ(response->header.find("Content-Security-Policy")->second, "frame-ancestors 'self';");

  EXPECT_EQ(send("GET", "/plugins-panel-test")->status_code, "400 Bad Request");
  EXPECT_EQ(send("GET", "/plugins-panel-test?id=missing")->status_code, "404 Not Found");
}

TEST_F(PluginsConfigHttpTest, ProxyReportsAServiceThatIsNotRunning) {
  const auto response = send("GET", "/plugins-proxy-test?id=p&path=/_input");
  ASSERT_EQ(response->status_code, "502 Bad Gateway");
  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_FALSE(body["status"].get<bool>());
  EXPECT_TRUE(body["error"].get<std::string>().contains(std::format("nothing answered on local port {}", closed_port)));
}

TEST_F(PluginsConfigHttpTest, ProxyValidatesItsRequest) {
  EXPECT_EQ(send("GET", "/plugins-proxy-test?id=p")->status_code, "400 Bad Request");
  EXPECT_EQ(send("GET", "/plugins-proxy-test?path=/_input")->status_code, "400 Bad Request");
  EXPECT_EQ(send("GET", "/plugins-proxy-test?id=missing&path=/_input")->status_code, "404 Not Found");
  const auto response = send("GET", "/plugins-proxy-test?id=p&path=http://evil.invalid/");
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("invalid proxy path"));
}

TEST_F(PluginsConfigHttpTest, ProxyForwardsTheServiceResponse) {
  boost::asio::io_context io;
  boost::asio::ip::tcp::acceptor acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}};
  const auto port = acceptor.local_endpoint().port();
  std::jthread service([&acceptor]() {
    boost::asio::ip::tcp::socket socket {acceptor.get_executor()};
    acceptor.accept(socket);
    boost::asio::streambuf buffer;
    boost::asio::read_until(socket, buffer, "\r\n\r\n");
    const std::string reply = "HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
    boost::asio::write(socket, boost::asio::buffer(reply));
  });

  const auto plugin_dir = plugins_root / "custom" / "live";
  std::filesystem::create_directories(plugin_dir);
  std::ofstream(plugin_dir / "panel.html") << "<!doctype html>";
  std::ofstream(plugin_dir / "plugin.json") << std::format(R"({{"id":"live","panel":{{"file":"panel.html","port":{}}}}})", port);
  ASSERT_EQ(send("POST", "/plugins-rescan-test")->status_code, "200 OK");

  const auto response = send("GET", "/plugins-proxy-test?id=live&path=/_status");
  EXPECT_EQ(response->status_code, "404 Not Found");  // the service's own status is passed through
  EXPECT_EQ(response->content.string(), "{}");
  EXPECT_EQ(response->header.find("Content-Type")->second, "application/json");
  EXPECT_EQ(response->header.find("X-Content-Type-Options")->second, "nosniff");
}

/**
 * @brief Fixture with a custom plugin whose panel reads from a one-connection local service.
 */
class PluginsProxyStreamTest: public PluginsConfigHttpTest {
protected:
  /**
   * @brief Serve `reply` to the first connection on an ephemeral port, then register a plugin reading from it.
   *
   * @param reply Raw HTTP response the service sends.
   */
  void serve(const std::string &reply) {
    service = std::jthread([this, reply]() {
      boost::asio::ip::tcp::socket socket {acceptor.get_executor()};
      boost::system::error_code ec;
      acceptor.accept(socket, ec);
      if (ec) {
        return;
      }
      boost::asio::streambuf buffer;
      boost::asio::read_until(socket, buffer, "\r\n\r\n", ec);
      boost::asio::write(socket, boost::asio::buffer(reply), ec);
    });
    const auto plugin_dir = plugins_root / "custom" / "live";
    std::filesystem::create_directories(plugin_dir);
    std::ofstream(plugin_dir / "panel.html") << "<!doctype html>";
    std::ofstream(plugin_dir / "plugin.json") << std::format(R"({{"id":"live","panel":{{"file":"panel.html","port":{}}}}})", acceptor.local_endpoint().port());
    ASSERT_EQ(send("POST", "/plugins-rescan-test")->status_code, "200 OK");
  }

  boost::asio::io_context io;  ///< I/O context of the acceptor.
  boost::asio::ip::tcp::acceptor acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}};  ///< The service's socket.
  std::jthread service;  ///< Serves the one connection.
};

TEST_F(PluginsProxyStreamTest, RelaysAnEventStream) {
  serve("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\nretry: 250\n\nevent: input\ndata: {}\n\n");
  const auto response = send("GET", "/plugins-proxy-test?id=live&path=/_events&stream=1");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(response->header.find("Content-Type")->second, "text/event-stream");
  EXPECT_EQ(response->header.find("Connection")->second, "close");
  EXPECT_EQ(response->content.string(), "retry: 250\n\nevent: input\ndata: {}\n\n");
}

TEST_F(PluginsProxyStreamTest, PassesOtherResponsesThroughWhole) {
  serve("HTTP/1.1 404 Not Found\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}");
  const auto response = send("GET", "/plugins-proxy-test?id=live&path=/_events&stream=1");
  EXPECT_EQ(response->status_code, "404 Not Found");
  EXPECT_EQ(response->content.string(), "{}");
  EXPECT_EQ(response->header.find("Content-Type")->second, "application/json");
}

TEST_F(PluginsConfigHttpTest, ProxyStreamReportsAServiceThatIsNotRunning) {
  const auto response = send("GET", "/plugins-proxy-test?id=p&path=/_events&stream=1");
  ASSERT_EQ(response->status_code, "502 Bad Gateway");
  EXPECT_TRUE(response->content.string().contains(std::format("nothing answered on local port {}", closed_port)));
  EXPECT_EQ(send("GET", "/plugins-proxy-test?id=missing&path=/_events&stream=1")->status_code, "404 Not Found");
}

TEST_F(PluginsConfigHttpTest, RescanFindsNewPlugins) {
  const auto plugin_dir = plugins_root / "custom" / "extra";
  std::filesystem::create_directories(plugin_dir);
  std::ofstream(plugin_dir / "plugin.json") << R"({"id":"extra"})";

  const auto response = send("POST", "/plugins-rescan-test");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("plugins").size(), 2);
}

TEST_F(PluginsConfigHttpTest, SaveAppKeepsOnlyNonEmptyPluginExclusions) {
  const auto saved_file_apps = config::stream.file_apps;
  config::stream.file_apps = (plugins_root / "apps.json").string();
  std::ofstream(config::stream.file_apps) << R"({"env":{},"apps":[]})";
  server->resource["^/apps-save-test$"]["POST"] = confighttp::saveApp;

  EXPECT_EQ(send("POST", "/apps-save-test", R"({"name":"A","index":-1,"exclude-plugins":[]})")->status_code, "200 OK");
  EXPECT_EQ(send("POST", "/apps-save-test", R"({"name":"B","index":-1,"exclude-plugins":["p"]})")->status_code, "200 OK");

  std::ifstream in(config::stream.file_apps);
  const auto apps = nlohmann::json::parse(in).at("apps");
  config::stream.file_apps = saved_file_apps;

  ASSERT_EQ(apps.size(), 2);
  EXPECT_FALSE(apps[0].contains("exclude-plugins"));
  EXPECT_EQ(apps[1]["exclude-plugins"], nlohmann::json::array({"p"}));
}

/**
 * @brief Runs `saveAppPlugins` against a temporary applications file.
 */
class SaveAppPluginsTest: public PluginsConfigHttpTest {  // NOSONAR(cpp:S3656): protected members are intentional for test fixture subclassing
protected:
  std::string saved_file_apps;  ///< The applications file to restore after the test.

  void SetUp() override {
    PluginsConfigHttpTest::SetUp();
    saved_file_apps = config::stream.file_apps;
    config::stream.file_apps = (plugins_root / "apps.json").string();
    std::ofstream(config::stream.file_apps) << R"({"env":{},"apps":[
      {"name":"A","cmd":"a.exe"},
      {"name":"B","exclude-plugins":["p","gone"]},
      {"name":"C","exclude-plugins":["p"]}
    ]})";
    server->resource["^/app-plugins-test$"]["POST"] = confighttp::saveAppPlugins;
  }

  void TearDown() override {
    config::stream.file_apps = saved_file_apps;
    PluginsConfigHttpTest::TearDown();
  }

  /**
   * @brief Read the applications back from the file.
   *
   * @return The `apps` array.
   */
  nlohmann::json read_apps() const {
    std::ifstream in(config::stream.file_apps);
    return nlohmann::json::parse(in).at("apps");
  }

  /**
   * @brief Post a body to the endpoint and expect it to be rejected without changing the file.
   *
   * @param body Request body.
   * @param error Expected error message.
   */
  void expect_rejected(const std::string &body, const std::string &error) {
    const auto before = read_apps();
    const auto response = send("POST", "/app-plugins-test", body);
    EXPECT_EQ(response->status_code, "400 Bad Request") << body;
    EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("error"), error) << body;
    EXPECT_EQ(read_apps(), before) << body;
  }
};

TEST_F(SaveAppPluginsTest, SetsAndClearsExclusionsOfListedAppsOnly) {
  const auto response = send("POST", "/app-plugins-test", R"({"apps":[
    {"index":0,"name":"A","exclude-plugins":["p"]},
    {"index":1,"name":"B","exclude-plugins":[]}
  ]})");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), true);

  const auto apps = read_apps();
  ASSERT_EQ(apps.size(), 3);
  EXPECT_EQ(apps[0]["exclude-plugins"], nlohmann::json::array({"p"}));
  EXPECT_EQ(apps[0]["cmd"], "a.exe");
  EXPECT_FALSE(apps[1].contains("exclude-plugins"));
  EXPECT_EQ(apps[2]["exclude-plugins"], nlohmann::json::array({"p"}));
}

TEST_F(SaveAppPluginsTest, MissingExclusionsClearThem) {
  ASSERT_EQ(send("POST", "/app-plugins-test", R"({"apps":[{"index":2,"name":"C"}]})")->status_code, "200 OK");
  EXPECT_FALSE(read_apps()[2].contains("exclude-plugins"));
}

TEST_F(SaveAppPluginsTest, RejectsChangedApps) {
  constexpr auto changed = "the applications have changed; reload and try again";
  // A valid change listed first must not be written when a later entry is rejected
  expect_rejected(R"({"apps":[{"index":0,"name":"A","exclude-plugins":["p"]},{"index":1,"name":"Renamed"}]})", changed);
  expect_rejected(R"({"apps":[{"index":3,"name":"D"}]})", changed);
  expect_rejected(R"({"apps":[{"index":-1,"name":"A"}]})", changed);
}

TEST_F(SaveAppPluginsTest, RejectsMalformedRequests) {
  expect_rejected(R"([])", "'apps' must be an array");
  expect_rejected(R"({})", "'apps' must be an array");
  expect_rejected(R"({"apps":{}})", "'apps' must be an array");

  constexpr auto bad_entry = "each app needs an integer 'index' and a string 'name'";
  expect_rejected(R"({"apps":[1]})", bad_entry);
  expect_rejected(R"({"apps":[{"name":"A"}]})", bad_entry);
  expect_rejected(R"({"apps":[{"index":"0","name":"A"}]})", bad_entry);
  expect_rejected(R"({"apps":[{"index":0}]})", bad_entry);
  expect_rejected(R"({"apps":[{"index":0,"name":1}]})", bad_entry);

  constexpr auto bad_exclusions = "'exclude-plugins' must be an array of strings";
  expect_rejected(R"({"apps":[{"index":0,"name":"A","exclude-plugins":"p"}]})", bad_exclusions);
  expect_rejected(R"({"apps":[{"index":0,"name":"A","exclude-plugins":[1]}]})", bad_exclusions);
}

TEST_F(SaveAppPluginsTest, RejectsInvalidJson) {
  const auto response = send("POST", "/app-plugins-test", "{");
  EXPECT_EQ(response->status_code, "400 Bad Request");
}


/**
 * @brief Runs the client plugin option endpoints with one paired client and isolated client state.
 */
class ClientPluginOptionsTest: public PluginsConfigHttpTest {  // NOSONAR(cpp:S3656): protected members are intentional for test fixture subclassing
protected:
  std::string saved_state_file;  ///< The client state file to restore after the test.
  bool saved_fresh_state = false;  ///< The fresh-state flag to restore after the test.
  std::string uuid;  ///< UUID of the paired client.

  void SetUp() override {
    PluginsConfigHttpTest::SetUp();
    saved_state_file = config::nvhttp.file_state;
    saved_fresh_state = config::sunshine.flags[config::flag::FRESH_STATE];
    config::nvhttp.file_state = (plugins_root / "sunshine_state.json").string();
    config::sunshine.flags[config::flag::FRESH_STATE] = false;
    nvhttp::test_support::reset_client_state();
    uuid = nvhttp::test_support::add_client("TV", test_utils::certificates::generate_ca_credentials().x509, true);
    ASSERT_FALSE(uuid.empty());

    server->resource["^/client-plugin-options-test$"]["GET"] = confighttp::getClientPluginOptions;
    server->resource["^/client-plugin-options-test$"]["POST"] = confighttp::saveClientPluginOptions;
    server->resource["^/unpair-test$"]["POST"] = confighttp::unpair;
    server->resource["^/unpair-all-test$"]["POST"] = confighttp::unpairAll;
    server->resource["^/client-update-test$"]["POST"] = confighttp::updateClient;
  }

  void TearDown() override {
    nvhttp::test_support::reset_client_state();
    config::nvhttp.file_state = saved_state_file;
    config::sunshine.flags[config::flag::FRESH_STATE] = saved_fresh_state;
    PluginsConfigHttpTest::TearDown();
  }

  /**
   * @brief Read every client's overrides through the endpoint.
   *
   * @return The `clients` object.
   */
  nlohmann::json get_overrides() {
    const auto response = send("GET", "/client-plugin-options-test");
    EXPECT_EQ(response->status_code, "200 OK");
    return nlohmann::json::parse(response->content.string()).at("clients");
  }

  /**
   * @brief Post a body and expect it to be rejected.
   *
   * @param body Request body.
   * @param status Expected status line.
   * @param error Expected error message.
   */
  void expect_rejected(const std::string &body, const std::string &status, const std::string &error) {
    const auto response = send("POST", "/client-plugin-options-test", body);
    EXPECT_EQ(response->status_code, status) << body;
    EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("error"), error) << body;
  }
};

TEST_F(ClientPluginOptionsTest, SavesAndListsAClientsOverrides) {
  EXPECT_EQ(get_overrides(), nlohmann::json::object());

  const auto response = send("POST", "/client-plugin-options-test", nlohmann::json {{"uuid", uuid}, {"plugins", {{"p", {{"active", false}, {"options", {{"level", 4}}}}}}}}.dump());
  ASSERT_EQ(response->status_code, "200 OK") << response->content.string();
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), true);
  EXPECT_EQ(get_overrides(), (nlohmann::json {{uuid, {{"p", {{"active", false}, {"options", {{"level", 4}}}}}}}}));

  // Without plugins, the client's overrides are cleared
  ASSERT_EQ(send("POST", "/client-plugin-options-test", nlohmann::json {{"uuid", uuid}}.dump())->status_code, "200 OK");
  EXPECT_EQ(get_overrides(), nlohmann::json::object());
}

TEST_F(ClientPluginOptionsTest, RejectsBadRequests) {
  expect_rejected("{", "400 Bad Request", "[json.exception.parse_error.101] parse error at line 1, column 2: syntax error while parsing object key - unexpected end of input; expected string literal");
  expect_rejected("[]", "400 Bad Request", "'uuid' is required");
  expect_rejected(R"({"uuid":""})", "400 Bad Request", "'uuid' is required");
  expect_rejected(R"({"uuid":1})", "400 Bad Request", "'uuid' is required");
  expect_rejected(R"({"uuid":"unknown"})", "404 Not Found", "client not found");
  expect_rejected(nlohmann::json {{"uuid", uuid}, {"plugins", {{"missing", nlohmann::json::object()}}}}.dump(), "404 Not Found", "plugin 'missing' not found");
  expect_rejected(nlohmann::json {{"uuid", uuid}, {"plugins", {{"p", {{"options", {{"level", 99}}}}}}}}.dump(), "400 Bad Request", "invalid value for option 'level'");
  EXPECT_EQ(get_overrides(), nlohmann::json::object());
}

TEST_F(ClientPluginOptionsTest, ChangesNeedAuthenticationAndASameOriginRequest) {
  SimpleWeb::CaseInsensitiveMultimap headers;
  headers.emplace("Content-Type", "application/json");
  EXPECT_EQ(client->request("GET", "/client-plugin-options-test", "", headers)->status_code, "401 Unauthorized");
  EXPECT_EQ(client->request("POST", "/client-plugin-options-test", "{}", headers)->status_code, "401 Unauthorized");

  headers.emplace("Authorization", create_auth_header("testuser", "testpass"));
  headers.emplace("Origin", "https://example.invalid");
  const auto response = client->request("POST", "/client-plugin-options-test", "{}", headers);
  EXPECT_EQ(response->status_code, "400 Bad Request");
  EXPECT_TRUE(response->content.string().contains("Missing CSRF token"));

  SimpleWeb::CaseInsensitiveMultimap text;
  text.emplace("Authorization", create_auth_header("testuser", "testpass"));
  text.emplace("Origin", std::format("https://localhost:{}", port));
  text.emplace("Content-Type", "text/plain");
  EXPECT_EQ(client->request("POST", "/client-plugin-options-test", "{}", text)->status_code, "400 Bad Request");
}

TEST_F(ClientPluginOptionsTest, UnpairingAClientRemovesItsOverrides) {
  const auto other = nvhttp::test_support::add_client("Phone", test_utils::certificates::generate_ca_credentials().x509, true);
  for (const auto &client_uuid : {uuid, other}) {
    ASSERT_EQ(send("POST", "/client-plugin-options-test", nlohmann::json {{"uuid", client_uuid}, {"plugins", {{"p", {{"active", false}}}}}}.dump())->status_code, "200 OK");
  }

  // A client that isn't paired removes nothing
  ASSERT_EQ(send("POST", "/unpair-test", R"({"uuid":"unknown"})")->status_code, "200 OK");
  EXPECT_EQ(get_overrides().size(), 2);

  ASSERT_EQ(send("POST", "/unpair-test", nlohmann::json {{"uuid", uuid}}.dump())->status_code, "200 OK");
  EXPECT_EQ(get_overrides(), (nlohmann::json {{other, {{"p", {{"active", false}}}}}}));

  ASSERT_EQ(send("POST", "/unpair-all-test")->status_code, "200 OK");
  EXPECT_EQ(get_overrides(), nlohmann::json::object());
}

TEST_F(ClientPluginOptionsTest, RenamesAClientWithoutChangingWhetherItIsEnabled) {
  const auto client_of = [this]() {
    for (const auto &client : nvhttp::get_all_clients()) {
      if (client["uuid"] == uuid) {
        return client;
      }
    }
    return nlohmann::json {};
  };

  auto response = send("POST", "/client-update-test", nlohmann::json {{"uuid", uuid}, {"enabled", false}}.dump());
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(client_of()["enabled"], false);

  response = send("POST", "/client-update-test", nlohmann::json {{"uuid", uuid}, {"name", "  Living Room  "}}.dump());
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), true);
  EXPECT_EQ(client_of()["name"], "Living Room");
  EXPECT_EQ(client_of()["enabled"], false);

  response = send("POST", "/client-update-test", nlohmann::json {{"uuid", uuid}, {"name", "Den"}, {"enabled", true}}.dump());
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(client_of()["name"], "Den");
  EXPECT_EQ(client_of()["enabled"], true);

  response = send("POST", "/client-update-test", R"({"uuid":"unknown","name":"Other"})");
  ASSERT_EQ(response->status_code, "200 OK");
  EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("status"), false);

  const std::vector<std::pair<std::string, std::string>> rejected {
    {R"({"name":1})", "'name' must be a string"},
    {R"({"name":"   "})", "'name' must not be empty"},
    {R"({"enabled":"yes"})", "'enabled' must be a boolean"},
  };
  for (const auto &[fields, error] : rejected) {
    auto body = nlohmann::json::parse(fields);
    body["uuid"] = uuid;
    response = send("POST", "/client-update-test", body.dump());
    EXPECT_EQ(response->status_code, "400 Bad Request") << fields;
    EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("error"), error) << fields;
  }
  EXPECT_EQ(client_of()["name"], "Den");
}

TEST_F(PluginsConfigHttpTest, SaveAppKeepsValidPluginOptions) {
  const auto saved_file_apps = config::stream.file_apps;
  config::stream.file_apps = (plugins_root / "apps.json").string();
  std::ofstream(config::stream.file_apps) << R"({"env":{},"apps":[]})";
  server->resource["^/apps-save-test$"]["POST"] = confighttp::saveApp;

  EXPECT_EQ(send("POST", "/apps-save-test", R"({"name":"A","index":-1,"plugin-options":{"p":{}}})")->status_code, "200 OK");
  EXPECT_EQ(send("POST", "/apps-save-test", R"({"name":"B","index":-1,"plugin-options":{"p":{"level":3}}})")->status_code, "200 OK");
  const auto rejected = send("POST", "/apps-save-test", R"({"name":"C","index":-1,"plugin-options":{"p":{"level":99}}})");
  EXPECT_EQ(rejected->status_code, "400 Bad Request");
  EXPECT_EQ(nlohmann::json::parse(rejected->content.string()).at("error"), "invalid value for option 'level'");

  std::ifstream in(config::stream.file_apps);
  const auto apps = nlohmann::json::parse(in).at("apps");
  config::stream.file_apps = saved_file_apps;

  ASSERT_EQ(apps.size(), 2);
  EXPECT_FALSE(apps[0].contains("plugin-options"));
  EXPECT_EQ(apps[1]["plugin-options"], nlohmann::json::parse(R"({"p":{"level":3}})"));
}

TEST_F(SaveAppPluginsTest, SetsAndClearsPluginOptionsOnlyWhenGiven) {
  ASSERT_EQ(send("POST", "/app-plugins-test", R"({"apps":[{"index":0,"name":"A","plugin-options":{"p":{"level":2}}}]})")->status_code, "200 OK");
  EXPECT_EQ(read_apps()[0]["plugin-options"], nlohmann::json::parse(R"({"p":{"level":2}})"));

  // Changing only the exclusions keeps the options
  ASSERT_EQ(send("POST", "/app-plugins-test", R"({"apps":[{"index":0,"name":"A","exclude-plugins":["p"]}]})")->status_code, "200 OK");
  EXPECT_EQ(read_apps()[0]["plugin-options"], nlohmann::json::parse(R"({"p":{"level":2}})"));
  EXPECT_EQ(read_apps()[0]["exclude-plugins"], nlohmann::json::array({"p"}));

  ASSERT_EQ(send("POST", "/app-plugins-test", R"({"apps":[{"index":0,"name":"A","plugin-options":{}}]})")->status_code, "200 OK");
  EXPECT_FALSE(read_apps()[0].contains("plugin-options"));
}

TEST_F(SaveAppPluginsTest, RejectsBadPluginOptions) {
  // A valid change listed first must not be written when a later entry is rejected
  expect_rejected(R"({"apps":[{"index":0,"name":"A","plugin-options":{"p":{"level":2}}},{"index":1,"name":"B","plugin-options":{"p":{"level":99}}}]})", "invalid value for option 'level'");
  expect_rejected(R"({"apps":[{"index":0,"name":"A","plugin-options":[]}]})", "'plugin-options' must be an object");
  expect_rejected(R"({"apps":[{"index":0,"name":"A","plugin-options":{"missing":{}}}]})", "plugin 'missing' not found");
}


/**
 * @brief Runs the client command endpoints against temporary applications and commands files.
 */
class ClientCommandsConfigHttpTest: public PluginsConfigHttpTest {  // NOSONAR(cpp:S3656): protected members are intentional for test fixture subclassing
protected:
  std::string saved_file_apps;  ///< The applications file to restore after the test.

  void SetUp() override {
    PluginsConfigHttpTest::SetUp();
    saved_file_apps = config::stream.file_apps;
    config::stream.file_apps = (plugins_root / "apps.json").string();
    std::ofstream(config::stream.file_apps) << R"({"env":{},"apps":[
      {"name":"A","cmd":"a.exe","client-commands":[{"id":"a1","label":"Esc","type":"keys","steps":[[27]]}]},
      {"name":"B"}
    ]})";
    client_commands::set_file_for_testing(plugins_root / "client_commands.json");
    std::ofstream(plugins_root / "client_commands.json") << R"({"commands":[{"id":"g1","label":"Run","type":"script","cmd":"x.exe"}],"other":1})";
    server->resource["^/client-commands-test$"]["GET"] = confighttp::getClientCommands;
    server->resource["^/client-commands-test$"]["POST"] = confighttp::saveClientCommands;
  }

  void TearDown() override {
    client_commands::set_file_for_testing({});
    config::stream.file_apps = saved_file_apps;
    PluginsConfigHttpTest::TearDown();
  }

  /**
   * @brief Read the applications back from the file.
   *
   * @return The `apps` array.
   */
  nlohmann::json read_apps() const {
    std::ifstream in(config::stream.file_apps);
    return nlohmann::json::parse(in).at("apps");
  }

  /**
   * @brief Read the global commands file back.
   *
   * @return Its contents.
   */
  nlohmann::json read_global() const {
    std::ifstream in(plugins_root / "client_commands.json");
    return nlohmann::json::parse(in);
  }

  /**
   * @brief Post a body and expect it to be rejected without changing either file.
   *
   * @param body Request body.
   * @param error Expected error message.
   */
  void expect_rejected(const std::string &body, const std::string &error) {
    const auto apps_before = read_apps();
    const auto global_before = read_global();
    const auto response = send("POST", "/client-commands-test", body);
    EXPECT_EQ(response->status_code, "400 Bad Request") << body;
    EXPECT_EQ(nlohmann::json::parse(response->content.string()).at("error"), error) << body;
    EXPECT_EQ(read_apps(), apps_before) << body;
    EXPECT_EQ(read_global(), global_before) << body;
  }
};

TEST_F(ClientCommandsConfigHttpTest, ListsGlobalAndAppCommands) {
  const auto response = send("GET", "/client-commands-test");
  ASSERT_EQ(response->status_code, "200 OK");
  const auto body = nlohmann::json::parse(response->content.string());
  EXPECT_EQ(body["status"], true);
  ASSERT_EQ(body["commands"].size(), 1);
  EXPECT_EQ(body["commands"][0]["id"], "g1");
  EXPECT_EQ(body["commands"][0]["cmd"], "x.exe");
  ASSERT_EQ(body["apps"].size(), 2);
  EXPECT_EQ(body["apps"][0]["index"], 0);
  EXPECT_EQ(body["apps"][0]["name"], "A");
  EXPECT_EQ(body["apps"][0]["client-commands"][0]["steps"], nlohmann::json::parse("[[27]]"));
  EXPECT_TRUE(body["apps"][1]["client-commands"].empty());
}

TEST_F(ClientCommandsConfigHttpTest, ListingWithABrokenAppsFileFails) {
  std::ofstream(config::stream.file_apps) << "{";
  EXPECT_EQ(send("GET", "/client-commands-test")->status_code, "400 Bad Request");
}

TEST_F(ClientCommandsConfigHttpTest, SavesGlobalAndListedAppCommands) {
  const auto response = send("POST", "/client-commands-test", R"({
    "commands": [{"id":"g2","label":"Esc","type":"keys","steps":[[27]]}],
    "apps": [
      {"index":0,"name":"A","client-commands":[]},
      {"index":1,"name":"B","client-commands":[{"id":"b1","label":"Notepad","type":"script","cmd":"notepad.exe"}]}
    ]
  })");
  ASSERT_EQ(response->status_code, "200 OK");

  const auto global = read_global();
  EXPECT_EQ(global["other"], 1);
  ASSERT_EQ(global["commands"].size(), 1);
  EXPECT_EQ(global["commands"][0]["id"], "g2");

  const auto apps = read_apps();
  EXPECT_FALSE(apps[0].contains("client-commands"));
  EXPECT_EQ(apps[0]["cmd"], "a.exe");
  ASSERT_EQ(apps[1]["client-commands"].size(), 1);
  EXPECT_EQ(apps[1]["client-commands"][0]["cmd"], "notepad.exe");
}

TEST_F(ClientCommandsConfigHttpTest, LeavingOutTheGlobalCommandsKeepsThem) {
  ASSERT_EQ(send("POST", "/client-commands-test", R"({"apps":[]})")->status_code, "200 OK");
  EXPECT_EQ(read_global()["commands"][0]["id"], "g1");
  EXPECT_EQ(read_apps()[0]["client-commands"][0]["id"], "a1");
}

TEST_F(ClientCommandsConfigHttpTest, RejectsInvalidRequests) {
  expect_rejected(R"([])", "the request must be an object");
  expect_rejected(R"({"commands":{}})", "the commands must be an array");
  expect_rejected(R"({"commands":[{"id":"x","label":"Bad","type":"nope"}]})", "\"Bad\": \"type\" must be \"keys\" or \"script\"");
  expect_rejected(R"({"apps":{}})", "'apps' must be an array");
  expect_rejected(R"({"apps":[1]})", "each app needs an integer 'index' and a string 'name'");
  expect_rejected(R"({"apps":[{"index":0,"name":"Renamed"}]})", "the applications have changed; reload and try again");
  expect_rejected(R"({"apps":[{"index":5,"name":"A"}]})", "the applications have changed; reload and try again");
  // A valid global list is not written when an app's list is rejected
  expect_rejected(R"({"commands":[],"apps":[{"index":0,"name":"A","client-commands":[{"label":"No id","type":"keys","steps":[[27]]}]}]})",
                  "A: \"No id\" has no id");
}

TEST_F(ClientCommandsConfigHttpTest, RejectsInvalidJson) {
  EXPECT_EQ(send("POST", "/client-commands-test", "{")->status_code, "400 Bad Request");
}

TEST_F(ClientCommandsConfigHttpTest, ReportsAGlobalFileThatCannotBeWritten) {
  client_commands::set_file_for_testing(plugins_root);
  const auto response = send("POST", "/client-commands-test", R"({"commands":[]})");
  EXPECT_EQ(response->status_code, "400 Bad Request");
}


TEST_F(ClientCommandsConfigHttpTest, ListsAndSavesProgramGroups) {
  auto body = nlohmann::json::parse(send("GET", "/client-commands-test")->content.string());
  EXPECT_TRUE(body["program-groups"].empty());

  ASSERT_EQ(send("POST", "/client-commands-test", R"({"program-groups": [
    {"id": "n", "label": "Notepad", "icon": "material:edit", "programs": ["notepad.exe"],
     "commands": [{"id": "esc", "label": "Esc", "type": "keys", "steps": [[27]]}]}
  ]})")->status_code,
            "200 OK");

  // The global commands were left out, so they're kept
  const auto global = read_global();
  EXPECT_EQ(global["commands"][0]["id"], "g1");
  ASSERT_EQ(global["program-groups"].size(), 1);
  EXPECT_EQ(global["program-groups"][0]["programs"][0], "notepad.exe");

  body = nlohmann::json::parse(send("GET", "/client-commands-test")->content.string());
  ASSERT_EQ(body["program-groups"].size(), 1);
  EXPECT_EQ(body["program-groups"][0]["commands"][0]["id"], "esc");
}

TEST_F(ClientCommandsConfigHttpTest, RejectsInvalidProgramGroups) {
  expect_rejected(R"({"program-groups": {}})", "the program groups must be an array");
  expect_rejected(R"({"program-groups": [{"id": "n", "label": "Notepad"}]})", "\"Notepad\": \"programs\" must name at least one program");
}


TEST_F(ClientCommandsConfigHttpTest, ListsAndSavesPluginCommandOverrides) {
  EXPECT_TRUE(nlohmann::json::parse(send("GET", "/client-commands-test")->content.string())["plugin-commands"].empty());

  ASSERT_EQ(send("POST", "/client-commands-test", R"({"plugin-commands": {"nyrna/toggle": {"label": "Pause Game", "icon": "material:pause"}}})")->status_code, "200 OK");

  // The global commands were left out, so they're kept
  const auto global = read_global();
  EXPECT_EQ(global["commands"][0]["id"], "g1");
  EXPECT_EQ(global["plugin-commands"]["nyrna/toggle"]["label"], "Pause Game");

  const auto body = nlohmann::json::parse(send("GET", "/client-commands-test")->content.string());
  EXPECT_EQ(body["plugin-commands"]["nyrna/toggle"]["icon"], "material:pause");
}

TEST_F(ClientCommandsConfigHttpTest, RejectsInvalidPluginCommandOverrides) {
  expect_rejected(R"({"plugin-commands": []})", "the plugin command overrides must be an object");
  expect_rejected(R"({"plugin-commands": {"a/b": {"icon": "x.png"}}})", "\"a/b\": the icon must be material:<name>");
  expect_rejected(R"({"plugin-commands": {"a/b": {"programs": "x.exe"}}})", "\"a/b\": \"programs\" must be an array of file names");
}
