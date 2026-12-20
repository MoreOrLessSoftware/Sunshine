/**
 * @file tests/unit/test_webui_auth.cpp
 * @brief Test src/webui_auth.cpp
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <filesystem>
#include <fstream>
#include <iterator>

// lib includes
#include <boost/algorithm/string/predicate.hpp>

// local includes
#include <src/config.h>
#include <src/crypto.h>
#include <src/utility.h>
#include <src/webui_auth.h>

using namespace std::literals;

namespace {
  const auto NOW = std::chrono::system_clock::now();  ///< Login time used by the session tests.

  /**
   * @brief Fixture that restores the Web UI credentials and provides a sessions file.
   */
  class WebuiAuthTest: public BaseTest {
  protected:
    void SetUp() override {
      BaseTest::SetUp();
      username = config::sunshine.username;
      password = config::sunshine.password;
      salt = config::sunshine.salt;
      config::sunshine.username = "user";
      config::sunshine.salt = "salt";
      config::sunshine.password = webui_auth::hash_password("pass", "salt", 10);
      webui_auth::clear_credential_cache();
      dir = std::filesystem::temp_directory_path() / "sunshine_test_webui_auth";  // NOSONAR(cpp:S5443): safe for tests
      std::filesystem::remove_all(dir);
      file = dir / "sessions.json";
    }

    void TearDown() override {
      config::sunshine.username = username;
      config::sunshine.password = password;
      config::sunshine.salt = salt;
      webui_auth::clear_credential_cache();
      std::filesystem::remove_all(dir);
      BaseTest::TearDown();
    }

    std::string username;
    std::string password;
    std::string salt;
    std::filesystem::path dir;
    std::filesystem::path file;
  };
}  // namespace

TEST_F(WebuiAuthTest, HashMatchesKnownVector) {
  // PBKDF2-HMAC-SHA256 of "password"/"salt" with one iteration
  EXPECT_TRUE(boost::iequals(webui_auth::hash_password("password", "salt", 1), "pbkdf2_sha256$1$120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"));
}

TEST_F(WebuiAuthTest, VerifiesBothFormats) {
  const auto old_hash = util::hex(crypto::hash("pass"s + "salt")).to_string();
  const auto new_hash = webui_auth::hash_password("pass", "salt", 10);
  for (const auto &hash : {old_hash, new_hash}) {
    EXPECT_TRUE(webui_auth::verify_password("pass", "salt", hash));
    EXPECT_FALSE(webui_auth::verify_password("other", "salt", hash));
    EXPECT_FALSE(webui_auth::verify_password("pass", "pepper", hash));
    EXPECT_TRUE(webui_auth::needs_rehash(hash));
  }
  EXPECT_FALSE(webui_auth::needs_rehash(webui_auth::hash_password("pass", "salt")));
}

TEST_F(WebuiAuthTest, RejectsMalformedHashes) {
  for (const auto *hash : {"", "pbkdf2_sha256", "pbkdf2_sha256$", "pbkdf2_sha256$10", "pbkdf2_sha256$10$", "pbkdf2_sha256$x$ab", "pbkdf2_sha256$-1$ab", "pbkdf2_sha256$10$ab"}) {
    EXPECT_FALSE(webui_auth::verify_password("pass", "salt", hash)) << hash;
  }
}

TEST_F(WebuiAuthTest, CachedCredentialsFollowPasswordChange) {
  EXPECT_TRUE(webui_auth::check_credentials("USER", "pass"));
  EXPECT_TRUE(webui_auth::check_credentials("user", "pass"));
  EXPECT_FALSE(webui_auth::check_credentials("user", "wrong"));
  EXPECT_FALSE(webui_auth::check_credentials("other", "pass"));

  config::sunshine.password = webui_auth::hash_password("changed", "salt", 10);
  EXPECT_FALSE(webui_auth::check_credentials("user", "pass"));

  config::sunshine.username.clear();
  EXPECT_FALSE(webui_auth::check_credentials("", "changed"));
}

TEST_F(WebuiAuthTest, SessionsExpire) {
  webui_auth::session_store_t store;
  const auto token = store.create("user", false, "addr", "agent", NOW);
  const auto remembered = store.create("user", true, "addr", "agent", NOW);
  EXPECT_FALSE(store.validate("", NOW));
  EXPECT_FALSE(store.validate("unknown", NOW));

  // Use keeps a session alive, up to its maximum age
  auto time = NOW;
  for (; time - NOW < webui_auth::SESSION_MAX_AGE; time += 11h) {
    EXPECT_TRUE(store.validate(token, time));
  }
  EXPECT_FALSE(store.validate(token, time));

  EXPECT_TRUE(store.validate(remembered, NOW + std::chrono::days(29)));
  EXPECT_FALSE(store.validate(remembered, NOW + std::chrono::days(30)));
  EXPECT_EQ(store.size(), 0);

  const auto idle = store.create("user", false, "addr", "agent", NOW);
  EXPECT_FALSE(store.validate(idle, NOW + 12h));
}

TEST_F(WebuiAuthTest, SessionsSurviveReopenWithoutExposingTokens) {
  webui_auth::session_store_t store;
  store.open(file);
  const auto token = store.create("user", true, "addr", "agent", NOW);
  const auto expired = store.create("user", false, "addr", "agent", NOW - 24h);

  std::ifstream in(file);
  const std::string saved {std::istreambuf_iterator<char> {in}, {}};
  in.close();
  EXPECT_EQ(saved.find(token), std::string::npos);

  webui_auth::session_store_t reopened;
  reopened.open(file);
  EXPECT_EQ(reopened.size(), 1);
  const auto id = reopened.validate(token);
  ASSERT_TRUE(id);
  const auto session = reopened.find(*id);
  ASSERT_TRUE(session);
  EXPECT_EQ(session->username, "user");
  EXPECT_TRUE(session->remember);
  EXPECT_EQ(session->address, "addr");
  EXPECT_EQ(session->user_agent, "agent");
  EXPECT_FALSE(reopened.find("unknown"));
  EXPECT_FALSE(reopened.validate(expired));
}

TEST_F(WebuiAuthTest, LastUseIsSavedOccasionally) {
  webui_auth::session_store_t store;
  store.open(file);
  const auto token = store.create("user", false, "addr", "agent", NOW - 11h);
  const auto id = store.validate(token, NOW);
  ASSERT_TRUE(id);

  webui_auth::session_store_t reopened;
  reopened.open(file);
  ASSERT_TRUE(reopened.find(*id));
  EXPECT_GT(reopened.find(*id)->last_seen, NOW - 1min);
}

TEST_F(WebuiAuthTest, PasswordResetWhileStoppedEndsSessions) {
  webui_auth::session_store_t store;
  store.open(file);
  store.create("user", true, "addr", "agent", NOW);

  config::sunshine.password = webui_auth::hash_password("reset", "salt", 10);
  webui_auth::session_store_t reopened;
  reopened.open(file);
  EXPECT_EQ(reopened.size(), 0);
}

TEST_F(WebuiAuthTest, DamagedSessionsFileIsIgnored) {
  std::filesystem::create_directories(dir);
  std::ofstream(file) << "{";
  webui_auth::session_store_t store;
  store.open(file);
  EXPECT_EQ(store.size(), 0);
}

TEST_F(WebuiAuthTest, UnwritableSessionsFileKeepsSessionsInMemory) {
  std::filesystem::create_directories(file.string() + ".tmp");
  webui_auth::session_store_t store;
  store.open(file);
  const auto token = store.create("user", false, "addr", "agent", NOW);
  EXPECT_TRUE(store.validate(token, NOW));
  EXPECT_FALSE(std::filesystem::exists(file));
}

TEST_F(WebuiAuthTest, RevokesSessions) {
  webui_auth::session_store_t store;
  const auto a = store.create("user", false, "addr", "agent", NOW);
  const auto b = store.create("user", false, "addr", "agent", NOW);
  const auto c = store.create("user", false, "addr", "agent", NOW);
  EXPECT_TRUE(store.revoke(a));
  EXPECT_FALSE(store.revoke(a));
  store.revoke_all_except(webui_auth::session_store_t::id_for(b));
  EXPECT_TRUE(store.validate(b, NOW));
  EXPECT_FALSE(store.validate(c, NOW));
  store.revoke_all_except("");
  EXPECT_EQ(store.size(), 0);
}

TEST_F(WebuiAuthTest, OldestSessionMakesRoom) {
  webui_auth::session_store_t store;
  const auto first = store.create("user", false, "addr", "agent", NOW - 1h);
  for (std::size_t i = 0; i < webui_auth::MAX_SESSIONS; ++i) {
    store.create("user", false, "addr", "agent", NOW);
  }
  EXPECT_EQ(store.size(), webui_auth::MAX_SESSIONS);
  EXPECT_FALSE(store.validate(first, NOW));
}

TEST_F(WebuiAuthTest, LimiterDelaysRepeatedFailures) {
  webui_auth::login_limiter_t limiter;
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < webui_auth::FREE_LOGIN_ATTEMPTS; ++i) {
    EXPECT_EQ(limiter.retry_after("a", start), 0s);
    limiter.failure("a", start);
  }
  EXPECT_EQ(limiter.retry_after("a", start), 1s);
  EXPECT_EQ(limiter.retry_after("b", start), 0s);
  EXPECT_EQ(limiter.retry_after("a", start + 1s), 0s);
  limiter.failure("a", start);
  EXPECT_EQ(limiter.retry_after("a", start), 2s);
  for (int i = 0; i < 20; ++i) {
    limiter.failure("a", start);
  }
  EXPECT_EQ(limiter.retry_after("a", start), 15min);
  EXPECT_EQ(limiter.retry_after("a", start + 15min), 0s);

  limiter.failure("a", start);
  limiter.success("a");
  EXPECT_EQ(limiter.retry_after("a", start), 0s);
}

TEST_F(WebuiAuthTest, Cookies) {
  EXPECT_EQ(webui_auth::find_cookie("a=1; sid=abc ; b=2", "sid"), "abc");
  EXPECT_EQ(webui_auth::find_cookie("xsid=1;junk;sid =z", "sid"), "z");
  EXPECT_FALSE(webui_auth::find_cookie("xsid=1; junk", "sid"));
  EXPECT_FALSE(webui_auth::find_cookie("", "sid"));
  EXPECT_EQ(webui_auth::session_cookie("sid", "t", false), "sid=t; Path=/; Secure; HttpOnly; SameSite=Lax");
  EXPECT_EQ(webui_auth::session_cookie("sid", "t", true), "sid=t; Path=/; Secure; HttpOnly; SameSite=Lax; Max-Age=2592000");
  EXPECT_EQ(webui_auth::clear_session_cookie("sid"), "sid=; Path=/; Secure; HttpOnly; SameSite=Lax; Max-Age=0");
}
