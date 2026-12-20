/**
 * @file src/webui_auth.h
 * @brief Declarations for Web UI login: password hashing, login sessions and login throttling.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace webui_auth {
  constexpr std::string_view PBKDF2_PREFIX = "pbkdf2_sha256";  ///< Tag that starts a PBKDF2 password hash.
  constexpr int PBKDF2_ITERATIONS = 600000;  ///< PBKDF2-HMAC-SHA256 iterations for new password hashes.

  constexpr auto SESSION_IDLE_TIMEOUT = std::chrono::hours(12);  ///< A session ends after this long unused.
  constexpr auto SESSION_MAX_AGE = std::chrono::days(7);  ///< A session ends this long after login, used or not.
  constexpr auto REMEMBERED_SESSION_MAX_AGE = std::chrono::days(30);  ///< A "remember me" session ends this long after login.
  constexpr auto SESSION_PERSIST_INTERVAL = std::chrono::minutes(5);  ///< How stale a saved last-use time may get.
  constexpr std::size_t MAX_SESSIONS = 64;  ///< Most sessions kept; the least recently used goes first.

  constexpr int FREE_LOGIN_ATTEMPTS = 5;  ///< Failed logins allowed from one address before it must wait.
  constexpr auto MAX_LOGIN_DELAY = std::chrono::minutes(15);  ///< Longest wait imposed after failed logins.
  constexpr auto LOGIN_FAILURE_MEMORY = std::chrono::minutes(15);  ///< Failures older than this are forgotten.

  constexpr auto CREDENTIAL_CACHE_LIFETIME = std::chrono::minutes(10);  ///< How long a verified Basic login is remembered.

  /**
   * @brief Hash a password with PBKDF2-HMAC-SHA256.
   *
   * @param password The password to hash.
   * @param salt The salt stored with the credentials.
   * @param iterations PBKDF2 iterations.
   * @return The hash as `pbkdf2_sha256$<iterations>$<hex>`.
   */
  std::string hash_password(std::string_view password, std::string_view salt, int iterations = PBKDF2_ITERATIONS);

  /**
   * @brief Check a password against a stored hash.
   *
   * Accepts both the PBKDF2 format and the older salted SHA-256 hex digest.
   *
   * @param password The password to check.
   * @param salt The salt stored with the credentials.
   * @param stored The stored hash.
   * @return True when the password matches.
   */
  bool verify_password(std::string_view password, std::string_view salt, std::string_view stored);

  /**
   * @brief Tell whether a stored hash should be replaced by a current PBKDF2 hash.
   *
   * @param stored The stored hash.
   * @return True for the older SHA-256 format or a PBKDF2 hash with fewer iterations.
   */
  bool needs_rehash(std::string_view stored);

  /**
   * @brief Check a username and password against the Web UI credentials in `config::sunshine`.
   *
   * The username is matched case-insensitively. Successful checks are remembered for
   * `CREDENTIAL_CACHE_LIFETIME`, so scripts using Basic authentication do not pay for PBKDF2 on every request.
   *
   * @param username The username given.
   * @param password The password given.
   * @return True when both match.
   */
  bool check_credentials(const std::string &username, const std::string &password);

  /**
   * @brief Forget every remembered successful credential check.
   */
  void clear_credential_cache();

  /**
   * @brief One logged-in browser.
   */
  struct session_t {
    std::string username;  ///< User that logged in.
    std::chrono::system_clock::time_point created;  ///< Login time.
    std::chrono::system_clock::time_point last_seen;  ///< Last time the session was used.
    std::chrono::system_clock::time_point saved_last_seen;  ///< Last-use time as last saved to disk.
    bool remember = false;  ///< Whether the user asked to stay logged in.
    std::string address;  ///< Address the login came from.
    std::string user_agent;  ///< Browser that logged in.
  };

  /**
   * @brief Login sessions, keyed by the SHA-256 of their token and optionally saved to a file.
   *
   * Only token hashes are kept, in memory and on disk, so the file cannot be used to log in.
   */
  class session_store_t {
  public:
    /**
     * @brief Use a file to keep sessions across restarts and load what it holds.
     *
     * Sessions saved under other Web UI credentials than the current ones are ignored.
     *
     * @param file The sessions file; empty keeps sessions in memory only.
     */
    void open(const std::filesystem::path &file);

    /**
     * @brief Start a session.
     *
     * @param username User that logged in.
     * @param remember Whether the session should last `REMEMBERED_SESSION_MAX_AGE`.
     * @param address Address the login came from.
     * @param user_agent Browser that logged in.
     * @param now Current time.
     * @return The new session's token, to hand to the browser.
     */
    std::string create(const std::string &username, bool remember, const std::string &address, const std::string &user_agent, std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

    /**
     * @brief Look up a session by token and mark it used.
     *
     * @param token Token from the browser.
     * @param now Current time.
     * @return The session id (the token's hash) when the session is valid.
     */
    std::optional<std::string> validate(std::string_view token, std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

    /**
     * @brief End the session a token belongs to.
     *
     * @param token Token from the browser.
     * @return True when a session ended.
     */
    bool revoke(std::string_view token);

    /**
     * @brief End every session except one.
     *
     * @param keep_id Id of the session to keep; empty ends all of them.
     */
    void revoke_all_except(std::string_view keep_id);

    /**
     * @brief Count the sessions held.
     *
     * @return Number of sessions, including ones not yet found expired.
     */
    std::size_t size() const;

    /**
     * @brief Find a session by id.
     *
     * @param id Session id.
     * @return A copy of the session, when it exists.
     */
    std::optional<session_t> find(std::string_view id) const;

    /**
     * @brief Compute the session id for a token.
     *
     * @param token Token from the browser.
     * @return Hex SHA-256 of the token.
     */
    static std::string id_for(std::string_view token);

    /**
     * @brief Tell whether a session has ended.
     *
     * @param session The session.
     * @param now Current time.
     * @return True when it is past its idle timeout or maximum age.
     */
    static bool expired(const session_t &session, std::chrono::system_clock::time_point now);

  private:
    /**
     * @brief Drop expired sessions and, past `MAX_SESSIONS`, the least recently used.
     *
     * @param now Current time.
     * @return True when any session was dropped.
     */
    bool prune(std::chrono::system_clock::time_point now);

    /**
     * @brief Write the sessions to the file, if one is open. Caller holds the lock.
     */
    void save();

    mutable std::mutex mutex_;  ///< Guards every member.
    std::filesystem::path file_;  ///< Sessions file; empty when kept in memory only.
    std::map<std::string, session_t, std::less<>> sessions_;  ///< Sessions by id.
  };

  /**
   * @brief Get the Web UI's session store.
   *
   * @return The process-wide store.
   */
  session_store_t &sessions();

  /**
   * @brief Slows down password guessing by making an address wait after repeated failed logins.
   */
  class login_limiter_t {
  public:
    /**
     * @brief Tell how long an address must wait before trying again.
     *
     * @param address Client address.
     * @param now Current time.
     * @return Zero when it may try now.
     */
    std::chrono::seconds retry_after(const std::string &address, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    /**
     * @brief Record a failed login.
     *
     * @param address Client address.
     * @param now Current time.
     */
    void failure(const std::string &address, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    /**
     * @brief Record a successful login, which clears the address's failures.
     *
     * @param address Client address.
     */
    void success(const std::string &address);

    /**
     * @brief Forget every address.
     */
    void clear();

  private:
    /**
     * @brief Failed logins from one address.
     */
    struct failures_t {
      int count = 0;  ///< Failures since the last success or since they were forgotten.
      std::chrono::steady_clock::time_point last;  ///< Time of the latest failure.
    };

    std::mutex mutex_;  ///< Guards `failures_`.
    std::map<std::string, failures_t, std::less<>> failures_;  ///< Failures by address.
  };

  /**
   * @brief Get the Web UI's login limiter.
   *
   * @return The process-wide limiter.
   */
  login_limiter_t &login_limiter();

  /**
   * @brief Find a cookie's value in a `Cookie` request header.
   *
   * @param header The header value.
   * @param name The cookie name.
   * @return The value, when the cookie is present.
   */
  std::optional<std::string> find_cookie(std::string_view header, std::string_view name);

  /**
   * @brief Build the `Set-Cookie` value that hands a session token to the browser.
   *
   * @param name The cookie name.
   * @param token The session token.
   * @param remember True to keep the cookie for `REMEMBERED_SESSION_MAX_AGE`; otherwise it ends with the browser session.
   * @return The header value.
   */
  std::string session_cookie(std::string_view name, std::string_view token, bool remember);

  /**
   * @brief Build the `Set-Cookie` value that removes the session cookie.
   *
   * @param name The cookie name.
   * @return The header value.
   */
  std::string clear_session_cookie(std::string_view name);
}  // namespace webui_auth
