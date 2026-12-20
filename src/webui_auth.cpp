/**
 * @file src/webui_auth.cpp
 * @brief Definitions for Web UI login: password hashing, login sessions and login throttling.
 */
// standard includes
#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <system_error>
#include <vector>

// lib includes
#include <boost/algorithm/string/predicate.hpp>
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>

// local includes
#include "config.h"
#include "crypto.h"
#include "logging.h"
#include "utility.h"
#include "webui_auth.h"

using namespace std::literals;

namespace webui_auth {
  namespace {
    /**
     * @brief Compare two strings in time that does not depend on where they differ.
     *
     * @param a First string.
     * @param b Second string.
     * @return True when they are equal.
     */
    bool equal_constant_time(std::string_view a, std::string_view b) {
      return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
    }

    /**
     * @brief Hex SHA-256 of a string.
     *
     * @param text The text.
     * @return Hex digest.
     */
    std::string sha256_hex(std::string_view text) {
      return util::hex_vec(crypto::hash(text));
    }

    /**
     * @brief Identify the current Web UI credentials without revealing them.
     *
     * Saved with the sessions, so a password reset made while Sunshine is stopped ends them.
     *
     * @return Hex digest of the stored salt and password hash.
     */
    std::string credentials_tag() {
      return sha256_hex(config::sunshine.salt + '$' + config::sunshine.password);
    }

    /**
     * @brief A parsed `pbkdf2_sha256$<iterations>$<hex>` hash.
     */
    struct pbkdf2_hash_t {
      int iterations = 0;  ///< PBKDF2 iterations.
      std::string_view digest;  ///< Hex digest.
    };

    /**
     * @brief Parse a PBKDF2 hash.
     *
     * @param stored The stored hash.
     * @return The parts, when it is a well-formed PBKDF2 hash.
     */
    std::optional<pbkdf2_hash_t> parse_pbkdf2(std::string_view stored) {
      if (!stored.starts_with(PBKDF2_PREFIX) || stored.size() <= PBKDF2_PREFIX.size() || stored[PBKDF2_PREFIX.size()] != '$') {
        return std::nullopt;
      }
      const auto rest = stored.substr(PBKDF2_PREFIX.size() + 1);
      const auto separator = rest.find('$');
      if (separator == std::string_view::npos) {
        return std::nullopt;
      }

      pbkdf2_hash_t hash;
      const auto count = rest.substr(0, separator);
      if (const auto [end, ec] = std::from_chars(count.data(), count.data() + count.size(), hash.iterations); ec != std::errc {} || end != count.data() + count.size() || hash.iterations <= 0) {
        return std::nullopt;
      }
      hash.digest = rest.substr(separator + 1);
      if (hash.digest.empty()) {
        return std::nullopt;
      }
      return hash;
    }

    /**
     * @brief Successful credential checks, by a hash of what was checked, with their expiry.
     *
     * @return The cache and its mutex.
     */
    auto &credential_cache() {
      static struct {
        std::mutex mutex;  ///< Guards `entries`.
        std::map<std::string, std::chrono::steady_clock::time_point, std::less<>> entries;  ///< Expiry by key.
      } cache;

      return cache;
    }

    /**
     * @brief Seconds since the epoch for a time point.
     *
     * @param time The time.
     * @return Seconds since the epoch.
     */
    std::int64_t to_seconds(std::chrono::system_clock::time_point time) {
      return std::chrono::duration_cast<std::chrono::seconds>(time.time_since_epoch()).count();
    }

    /**
     * @brief Time point for seconds since the epoch.
     *
     * @param seconds Seconds since the epoch.
     * @return The time.
     */
    std::chrono::system_clock::time_point from_seconds(std::int64_t seconds) {
      return std::chrono::system_clock::time_point {std::chrono::seconds {seconds}};
    }
  }  // namespace

  std::string hash_password(std::string_view password, std::string_view salt, int iterations) {
    std::array<unsigned char, 32> digest {};
    PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), reinterpret_cast<const unsigned char *>(salt.data()), static_cast<int>(salt.size()), iterations, EVP_sha256(), static_cast<int>(digest.size()), digest.data());
    return std::string {PBKDF2_PREFIX} + '$' + std::to_string(iterations) + '$' + util::hex_vec(digest, true);
  }

  bool verify_password(std::string_view password, std::string_view salt, std::string_view stored) {
    if (const auto pbkdf2 = parse_pbkdf2(stored)) {
      return equal_constant_time(hash_password(password, salt, pbkdf2->iterations), stored);
    }
    if (stored.starts_with(PBKDF2_PREFIX)) {
      return false;
    }

    // Older format: hex SHA-256 of the password followed by the salt
    std::string salted {password};
    salted += salt;
    const auto hash = sha256_hex(salted);
    return stored.size() == hash.size() && boost::iequals(hash, stored);
  }

  bool needs_rehash(std::string_view stored) {
    const auto pbkdf2 = parse_pbkdf2(stored);
    return !pbkdf2 || pbkdf2->iterations < PBKDF2_ITERATIONS;
  }

  bool check_credentials(const std::string &username, const std::string &password) {
    if (config::sunshine.username.empty() || !boost::iequals(username, config::sunshine.username)) {
      return false;
    }

    std::string key_source = config::sunshine.username;
    key_source += '\0';
    key_source += password;
    key_source += '\0';
    key_source += config::sunshine.salt;
    key_source += '\0';
    key_source += config::sunshine.password;
    const auto key = sha256_hex(key_source);

    auto &cache = credential_cache();
    const auto now = std::chrono::steady_clock::now();
    {
      std::scoped_lock lock(cache.mutex);
      if (const auto it = cache.entries.find(key); it != cache.entries.end() && it->second > now) {
        return true;
      }
    }

    if (!verify_password(password, config::sunshine.salt, config::sunshine.password)) {
      return false;
    }

    std::scoped_lock lock(cache.mutex);
    std::erase_if(cache.entries, [&now](const auto &entry) {
      return entry.second <= now;
    });
    cache.entries[key] = now + CREDENTIAL_CACHE_LIFETIME;
    return true;
  }

  void clear_credential_cache() {
    auto &cache = credential_cache();
    std::scoped_lock lock(cache.mutex);
    cache.entries.clear();
  }

  void session_store_t::open(const std::filesystem::path &file) {
    std::scoped_lock lock(mutex_);
    file_ = file;
    sessions_.clear();
    if (file_.empty()) {
      return;
    }

    std::error_code ec;
    if (!std::filesystem::exists(file_, ec)) {
      return;
    }

    try {
      std::ifstream in(file_);
      const auto tree = nlohmann::json::parse(in);
      if (tree.value("credentials", "") != credentials_tag()) {
        BOOST_LOG(info) << "Web UI: the password changed, so earlier logins have ended"sv;
        return;
      }
      for (const auto &item : tree.value("sessions", nlohmann::json::array())) {
        session_t session;
        session.username = item.at("username").get<std::string>();
        session.created = from_seconds(item.at("created").get<std::int64_t>());
        session.last_seen = from_seconds(item.at("last_seen").get<std::int64_t>());
        session.saved_last_seen = session.last_seen;
        session.remember = item.value("remember", false);
        session.address = item.value("address", "");
        session.user_agent = item.value("user_agent", "");
        sessions_.emplace(item.at("id").get<std::string>(), std::move(session));
      }
    } catch (const std::exception &e) {
      BOOST_LOG(warning) << "Web UI: couldn't read login sessions from ["sv << file_.string() << "]: "sv << e.what();
      sessions_.clear();
    }

    if (prune(std::chrono::system_clock::now())) {
      save();
    }
  }

  std::string session_store_t::create(const std::string &username, bool remember, const std::string &address, const std::string &user_agent, std::chrono::system_clock::time_point now) {
    auto token = util::hex_vec(crypto::rand(32));

    session_t session;
    session.username = username;
    session.created = now;
    session.last_seen = now;
    session.saved_last_seen = now;
    session.remember = remember;
    session.address = address;
    session.user_agent = user_agent.substr(0, 256);

    std::scoped_lock lock(mutex_);
    sessions_.insert_or_assign(id_for(token), std::move(session));
    prune(now);
    save();
    return token;
  }

  std::optional<std::string> session_store_t::validate(std::string_view token, std::chrono::system_clock::time_point now) {
    if (token.empty()) {
      return std::nullopt;
    }
    auto id = id_for(token);

    std::scoped_lock lock(mutex_);
    const auto it = sessions_.find(id);
    if (it == sessions_.end()) {
      return std::nullopt;
    }
    if (expired(it->second, now)) {
      sessions_.erase(it);
      save();
      return std::nullopt;
    }

    it->second.last_seen = std::max(it->second.last_seen, now);
    if (it->second.last_seen - it->second.saved_last_seen >= SESSION_PERSIST_INTERVAL) {
      save();
    }
    return id;
  }

  bool session_store_t::revoke(std::string_view token) {
    std::scoped_lock lock(mutex_);
    const auto it = sessions_.find(id_for(token));
    if (it == sessions_.end()) {
      return false;
    }
    sessions_.erase(it);
    save();
    return true;
  }

  void session_store_t::revoke_all_except(std::string_view keep_id) {
    std::scoped_lock lock(mutex_);
    std::erase_if(sessions_, [&keep_id](const auto &entry) {
      return entry.first != keep_id;
    });
    save();
  }

  std::size_t session_store_t::size() const {
    std::scoped_lock lock(mutex_);
    return sessions_.size();
  }

  std::optional<session_t> session_store_t::find(std::string_view id) const {
    std::scoped_lock lock(mutex_);
    if (const auto it = sessions_.find(id); it != sessions_.end()) {
      return it->second;
    }
    return std::nullopt;
  }

  std::string session_store_t::id_for(std::string_view token) {
    return sha256_hex(token);
  }

  bool session_store_t::expired(const session_t &session, std::chrono::system_clock::time_point now) {
    if (session.remember) {
      return now - session.created >= REMEMBERED_SESSION_MAX_AGE;
    }
    return now - session.last_seen >= SESSION_IDLE_TIMEOUT || now - session.created >= SESSION_MAX_AGE;
  }

  bool session_store_t::prune(std::chrono::system_clock::time_point now) {
    const auto removed = std::erase_if(sessions_, [&now](const auto &entry) {
      return expired(entry.second, now);
    });

    bool dropped = removed > 0;
    while (sessions_.size() > MAX_SESSIONS) {
      const auto oldest = std::ranges::min_element(sessions_, {}, [](const auto &entry) {
        return entry.second.last_seen;
      });
      sessions_.erase(oldest);
      dropped = true;
    }
    return dropped;
  }

  void session_store_t::save() {
    for (auto &[id, session] : sessions_) {
      session.saved_last_seen = session.last_seen;
    }
    if (file_.empty()) {
      return;
    }

    auto list = nlohmann::json::array();
    for (const auto &[id, session] : sessions_) {
      list.push_back({
        {"id", id},
        {"username", session.username},
        {"created", to_seconds(session.created)},
        {"last_seen", to_seconds(session.last_seen)},
        {"remember", session.remember},
        {"address", session.address},
        {"user_agent", session.user_agent},
      });
    }

    nlohmann::json tree;
    tree["credentials"] = credentials_tag();
    tree["sessions"] = std::move(list);
    auto temp = file_;
    temp += ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    {
      std::ofstream out(temp, std::ios::trunc);
      out << tree.dump(2);
      if (!out) {
        BOOST_LOG(warning) << "Web UI: couldn't write login sessions to ["sv << temp.string() << ']';
        return;
      }
    }
    std::filesystem::rename(temp, file_, ec);
    if (ec) {
      BOOST_LOG(warning) << "Web UI: couldn't save login sessions to ["sv << file_.string() << "]: "sv << ec.message();
    }
  }

  session_store_t &sessions() {
    static session_store_t store;
    return store;
  }

  std::chrono::seconds login_limiter_t::retry_after(const std::string &address, std::chrono::steady_clock::time_point now) {
    std::scoped_lock lock(mutex_);
    const auto it = failures_.find(address);
    if (it == failures_.end()) {
      return std::chrono::seconds::zero();
    }
    if (now - it->second.last >= LOGIN_FAILURE_MEMORY) {
      failures_.erase(it);
      return std::chrono::seconds::zero();
    }
    if (it->second.count < FREE_LOGIN_ATTEMPTS) {
      return std::chrono::seconds::zero();
    }

    const auto doublings = std::min(it->second.count - FREE_LOGIN_ATTEMPTS, 10);
    const auto delay = std::min<std::chrono::seconds>(std::chrono::seconds {1LL << doublings}, MAX_LOGIN_DELAY);
    const auto waited = std::chrono::duration_cast<std::chrono::seconds>(now - it->second.last);
    return waited >= delay ? std::chrono::seconds::zero() : delay - waited;
  }

  void login_limiter_t::failure(const std::string &address, std::chrono::steady_clock::time_point now) {
    std::scoped_lock lock(mutex_);
    std::erase_if(failures_, [&now](const auto &entry) {
      return now - entry.second.last >= LOGIN_FAILURE_MEMORY;
    });
    auto &entry = failures_[address];
    ++entry.count;
    entry.last = now;
  }

  void login_limiter_t::success(const std::string &address) {
    std::scoped_lock lock(mutex_);
    failures_.erase(address);
  }

  void login_limiter_t::clear() {
    std::scoped_lock lock(mutex_);
    failures_.clear();
  }

  login_limiter_t &login_limiter() {
    static login_limiter_t limiter;
    return limiter;
  }

  std::optional<std::string> find_cookie(std::string_view header, std::string_view name) {
    while (!header.empty()) {
      const auto end = header.find(';');
      auto pair = header.substr(0, end);
      header = end == std::string_view::npos ? std::string_view {} : header.substr(end + 1);

      while (!pair.empty() && pair.front() == ' ') {
        pair.remove_prefix(1);
      }
      const auto equals = pair.find('=');
      if (equals == std::string_view::npos) {
        continue;
      }
      auto key = pair.substr(0, equals);
      while (!key.empty() && key.back() == ' ') {
        key.remove_suffix(1);
      }
      if (key == name) {
        auto value = pair.substr(equals + 1);
        while (!value.empty() && value.back() == ' ') {
          value.remove_suffix(1);
        }
        return std::string {value};
      }
    }
    return std::nullopt;
  }

  std::string session_cookie(std::string_view name, std::string_view token, bool remember) {
    std::string cookie {name};
    cookie += '=';
    cookie += token;
    cookie += "; Path=/; Secure; HttpOnly; SameSite=Lax";
    if (remember) {
      cookie += "; Max-Age=" + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(REMEMBERED_SESSION_MAX_AGE).count());
    }
    return cookie;
  }

  std::string clear_session_cookie(std::string_view name) {
    std::string cookie {name};
    cookie += "=; Path=/; Secure; HttpOnly; SameSite=Lax; Max-Age=0";
    return cookie;
  }
}  // namespace webui_auth
