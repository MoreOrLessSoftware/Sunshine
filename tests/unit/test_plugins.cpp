/**
 * @file tests/unit/test_plugins.cpp
 * @brief Test src/plugins.* and the plugin integration in src/process.*.
 */
// test includes
#include "../tests_common.h"
#include "../zip_test_utils.h"

// standard includes
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <thread>

// lib includes
#include <boost/algorithm/string.hpp>
#include <boost/asio.hpp>
#include <nlohmann/json.hpp>
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  #include <tray.h>
#endif

// local includes
#include <src/audio.h>
#include <src/config.h>
#include <src/plugins.h>
#include <src/process.h>
#include <src/rtsp.h>
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  #include <src/system_tray.h>
#endif
#ifdef _WIN32
  // clang-format off
  // after boost/asio.h, which needs winsock2.h first; windows.h must come before aclapi.h
  #include <windows.h>
  #include <aclapi.h>
  // clang-format on
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;
using test_utils::zip::make_zip;
using test_utils::zip::sha256_of;
using test_utils::zip::zip_entry_t;
using namespace std::literals;

namespace {
  /**
   * @brief Arguments of one call to the test script runner.
   */
  struct runner_call_t {
    std::string command;  ///< Command line.
    bool elevated;  ///< Whether elevation was requested.
    std::map<std::string, std::string> env;  ///< Variables passed to the script.
    fs::path working_dir;  ///< Directory the script starts in.
    fs::path log_file;  ///< File receiving the output.
  };

  /**
   * @brief Write text to a file, creating parent directories.
   *
   * @param path File to write.
   * @param content Text to write.
   */
  void write_text(const fs::path &path, const std::string &content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
  }

  /**
   * @brief Read a whole file.
   *
   * @param path File to read.
   * @return File contents, or an empty string when missing.
   */
  std::string read_text(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
  }

  /**
   * @brief Find a plugin in the output of `plugins::list()`.
   *
   * @param list Plugin array.
   * @param id Plugin ID.
   * @return The plugin object, or `null` when absent.
   */
  json find_plugin(const json &list, const std::string &id) {
    for (const auto &plugin : list) {
      if (plugin["id"] == id) {
        return plugin;
      }
    }
    return nullptr;
  }

#ifdef _WIN32
  /**
   * @brief Read a file's DACL.
   *
   * @param path File or folder.
   * @param descriptor Receives the security descriptor to free with LocalFree().
   * @return The DACL, or `nullptr` when it couldn't be read.
   */
  PACL read_dacl(const fs::path &path, PSECURITY_DESCRIPTOR &descriptor) {
    PACL dacl = nullptr;
    descriptor = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS) {
      return nullptr;
    }
    return dacl;
  }

  /**
   * @brief Return the Users group's SID.
   *
   * @param buffer Receives the SID.
   * @return The SID in `buffer`.
   */
  PSID users_sid(std::array<BYTE, SECURITY_MAX_SID_SIZE> &buffer) {
    DWORD size = static_cast<DWORD>(buffer.size());
    CreateWellKnownSid(WinBuiltinUsersSid, nullptr, buffer.data(), &size);
    return buffer.data();
  }

  /**
   * @brief Check whether the Users group can modify a file, from allow ACEs of its own or inherited ones.
   *
   * @param path File or folder.
   * @return `true` when an ACE that applies to it grants the Users group write and delete access.
   */
  bool users_can_modify(const fs::path &path) {
    std::array<BYTE, SECURITY_MAX_SID_SIZE> sid_buffer {};
    const auto users = users_sid(sid_buffer);
    PSECURITY_DESCRIPTOR descriptor;
    const auto dacl = read_dacl(path, descriptor);
    bool result = false;
    for (DWORD i = 0; dacl && i < dacl->AceCount; ++i) {
      void *ace = nullptr;
      if (GetAce(dacl, i, &ace) && static_cast<ACE_HEADER *>(ace)->AceType == ACCESS_ALLOWED_ACE_TYPE && !(static_cast<ACE_HEADER *>(ace)->AceFlags & INHERIT_ONLY_ACE)) {
        const auto *allowed = static_cast<ACCESS_ALLOWED_ACE *>(ace);
        const DWORD needed = FILE_GENERIC_WRITE | DELETE;
        if ((allowed->Mask & needed) == needed && EqualSid(const_cast<DWORD *>(&allowed->SidStart), users)) {
          result = true;
        }
      }
    }
    LocalFree(descriptor);
    return result;
  }

  /**
   * @brief Count the Users group's ACEs that aren't inherited.
   *
   * @param path File or folder.
   * @return Number of explicit ACEs for the Users group.
   */
  int explicit_users_aces(const fs::path &path) {
    std::array<BYTE, SECURITY_MAX_SID_SIZE> sid_buffer {};
    const auto users = users_sid(sid_buffer);
    PSECURITY_DESCRIPTOR descriptor;
    const auto dacl = read_dacl(path, descriptor);
    int count = 0;
    for (DWORD i = 0; dacl && i < dacl->AceCount; ++i) {
      void *ace = nullptr;
      if (GetAce(dacl, i, &ace) && !(static_cast<ACE_HEADER *>(ace)->AceFlags & INHERITED_ACE) &&
          static_cast<ACE_HEADER *>(ace)->AceType == ACCESS_ALLOWED_ACE_TYPE &&
          EqualSid(const_cast<DWORD *>(&static_cast<ACCESS_ALLOWED_ACE *>(ace)->SidStart), users)) {
        ++count;
      }
    }
    LocalFree(descriptor);
    return count;
  }
#endif

  /**
   * @brief A manifest with every script and an option of each type.
   *
   * @param id Plugin ID.
   * @param order Plugin order.
   * @return Manifest JSON.
   */
  json full_manifest(const std::string &id, int order = 100) {
    return {
      {"id", id},
      {"name", "Plugin " + id},
      {"version", "1.2.3"},
      {"summary", "Tests things"},
      {"description", "A test plugin"},
      {"author", "Tester"},
      {"homepage", "https://example.invalid"},
      {"notice", "Set it up first"},
      {"notice_url", "https://example.invalid/setup"},
      {"order", order},
      {"elevated", true},
      {"manages_display", true},
      {"idle_only", true},
      {"restart_after_change", true},
      {"default_active", true},
      {"uninstall_with_sunshine", true},
      {"config_section", "video"},
      {"scripts", {{"install", "install.ps1"}, {"uninstall", "uninstall.ps1"}, {"do", "do.ps1"}, {"undo", "undo.ps1"}, {"status", "status.ps1"}}},
      {"options", json::array({
                    {{"id", "enabled"}, {"type", "boolean"}, {"label", "Enabled"}, {"default", true}},
                    {{"id", "multiplier"}, {"type", "number"}, {"label", "Multiplier"}, {"description", "Scale"}, {"default", 2}, {"min", 1}, {"max", 8}, {"step", 1}},
                    {{"id", "name"}, {"type", "string"}, {"default", "Global"}},
                    {{"id", "mode"}, {"type", "choice"}, {"default", "off"}, {"choices", json::array({"off", {{"value", "on"}, {"label", "On"}}})}},
                  })},
    };
  }

  /**
   * @brief A manifest with an apply script that runs when the `mode` option changes.
   *
   * @param id Plugin ID.
   * @return Manifest JSON.
   */
  json apply_manifest(const std::string &id) {
    auto manifest = full_manifest(id);
    manifest["scripts"]["apply"] = "apply.ps1";
    manifest["options"][3]["apply"] = true;
    return manifest;
  }

  /**
   * @brief A manifest whose `mode` option lists more values with `choices.ps1`.
   *
   * @param id Plugin ID.
   * @return Manifest JSON.
   */
  json choices_manifest(const std::string &id) {
    auto manifest = full_manifest(id);
    manifest["options"][3]["choices_script"] = "choices.ps1";
    manifest["options"][3]["choices"][1]["group"] = "Fixed";
    return manifest;
  }
}  // namespace

/**
 * @brief Fixture with temporary plugin directories and a recording script runner.
 */
class PluginsTest: public BaseTest {
protected:
  void SetUp() override {
    BaseTest::SetUp();
    root = fs::temp_directory_path() / "sunshine_plugins_test";  // NOSONAR(cpp:S5443): safe for tests
    remove_root();
    builtin_dir = root / "builtin";
    custom_dir = root / "custom";
    data_dir = root / "data";
    state_file = root / "plugins.json";
    updates_dir = root / "updates";
    fs::create_directories(builtin_dir);
    fs::create_directories(custom_dir);

    plugins::set_script_runner_for_testing(recorder());
    plugins::set_catalog_url_for_testing({});  // tests that use a catalog serve their own
  }

  /**
   * @brief Return a script runner that records its calls in `calls` and returns `runner_exit_code`.
   *
   * @return The runner.
   */
  plugins::script_runner_t recorder() {
    return [this](const std::string &command, bool elevated, const std::map<std::string, std::string> &env, const fs::path &working_dir, const fs::path &log_file, std::stop_token) {
      std::scoped_lock lock {calls_mutex};
      calls.push_back({command, elevated, env, working_dir, log_file});
      return runner_exit_code;
    };
  }

  /**
   * @brief Delete the test's folder, which a script that was just stopped can hold for a moment longer.
   *
   * It must not throw: that would skip the rest of TearDown(), which gives std::cout its own buffer back.
   */
  void remove_root() const {
    std::error_code ec;
    for (int attempt = 0; attempt < 100; ++attempt) {
      fs::remove_all(root, ec);
      if (!ec) {
        return;
      }
      std::this_thread::sleep_for(50ms);
    }
    ADD_FAILURE() << "Couldn't delete " << root << ": " << ec.message();
  }

  void TearDown() override {
    plugins::cancel_task();
    plugins::reset_script_runner_for_testing();
    plugins::reset_session_check_for_testing();
    plugins::reset_fetcher_for_testing();
    plugins::reset_catalog_url_for_testing();
    plugins::set_app_check({});
    plugins::set_choices_timeout_for_testing(plugins::DEFAULT_CHOICES_TIMEOUT);
    plugins::set_change_callback({});
    plugins::set_activation_callback({});
    plugins::set_failure_callback({});
    plugins::set_stream_check({});
    plugins::set_restart_callback({});
    plugins::load({});
    client_commands::set_foreground_program_for_testing(std::nullopt);
    client_commands::set_running_programs_for_testing(std::nullopt);
    client_commands::set_file_for_testing({});
    remove_root();
    BaseTest::TearDown();
  }

  /**
   * @brief Return the temporary plugin locations.
   *
   * @return Paths under the test root.
   */
  plugins::paths_t paths() const {
    return {builtin_dir, custom_dir, data_dir, state_file, updates_dir};
  }

  /**
   * @brief Create a plugin directory.
   *
   * @param parent Bundled or custom root.
   * @param dir_name Directory name.
   * @param manifest Manifest to write.
   * @return Plugin directory.
   */
  static fs::path write_plugin(const fs::path &parent, const std::string &dir_name, const json &manifest) {
    const auto dir = parent / dir_name;
    write_text(dir / "plugin.json", manifest.dump(2));
    if (manifest.contains("scripts")) {
      for (const auto &[_, script] : manifest["scripts"].items()) {
        write_text(dir / script.get<std::string>(), "exit 0\n");
      }
    }
    return dir;
  }

  fs::path root;  ///< Test root directory.
  fs::path builtin_dir;  ///< Bundled plugins.
  fs::path custom_dir;  ///< Custom plugins.
  fs::path data_dir;  ///< Plugin data.
  fs::path state_file;  ///< Persisted state.
  fs::path updates_dir;  ///< Updates of bundled plugins.
  std::mutex calls_mutex;  ///< Guards `calls`.
  std::vector<runner_call_t> calls;  ///< Calls made to the script runner.
  int runner_exit_code = 0;  ///< Exit code the runner returns.
};

TEST(PluginsIdTest, AcceptsValidIds) {
  EXPECT_TRUE(plugins::is_valid_id("virtual-display"));
  EXPECT_TRUE(plugins::is_valid_id("a"));
  EXPECT_TRUE(plugins::is_valid_id("1plugin.v2_x"));
  EXPECT_TRUE(plugins::is_valid_id(std::string(64, 'a')));
}

TEST(PluginsIdTest, RejectsInvalidIds) {
  EXPECT_FALSE(plugins::is_valid_id(""));
  EXPECT_FALSE(plugins::is_valid_id(std::string(65, 'a')));
  EXPECT_FALSE(plugins::is_valid_id("-plugin"));
  EXPECT_FALSE(plugins::is_valid_id(".plugin"));
  EXPECT_FALSE(plugins::is_valid_id("Plugin"));
  EXPECT_FALSE(plugins::is_valid_id("my plugin"));
  EXPECT_FALSE(plugins::is_valid_id("../x"));
}

TEST_F(PluginsTest, ParseManifestAppliesDefaults) {
  std::string error;
  const auto manifest = plugins::parse_manifest({{"id", "minimal"}}, builtin_dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->id, "minimal");
  EXPECT_EQ(manifest->name, "minimal");
  EXPECT_EQ(manifest->order, 1000);
  EXPECT_FALSE(manifest->elevated);
  EXPECT_FALSE(manifest->manages_display);
  EXPECT_FALSE(manifest->idle_only);
  EXPECT_FALSE(manifest->restart_after_change);
  EXPECT_FALSE(manifest->default_active);
  EXPECT_FALSE(manifest->uninstall_with_sunshine);
  EXPECT_TRUE(manifest->config_section.empty());
  EXPECT_TRUE(manifest->scripts.status.empty());
  EXPECT_TRUE(manifest->builtin);
  EXPECT_EQ(manifest->dir, builtin_dir);
  EXPECT_TRUE(manifest->scripts.install.empty());
  EXPECT_TRUE(manifest->options.empty());
  EXPECT_TRUE(manifest->user_writable.empty());
}

TEST_F(PluginsTest, ParseManifestReadsUserWritableFolders) {
  std::string error;
  const auto manifest = plugins::parse_manifest({{"id", "p"}, {"user_writable", json::array({".", "session-trace", "cache/images_1.x"})}}, builtin_dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->user_writable, (std::vector<std::string> {".", "session-trace", "cache/images_1.x"}));
}

TEST_F(PluginsTest, ParseManifestReadsEveryField) {
  const auto dir = write_plugin(builtin_dir, "full", full_manifest("full", 42));
  std::string error;
  const auto manifest = plugins::parse_manifest(full_manifest("full", 42), dir, false, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->name, "Plugin full");
  EXPECT_EQ(manifest->version, "1.2.3");
  EXPECT_EQ(manifest->summary, "Tests things");
  EXPECT_EQ(manifest->description, "A test plugin");
  EXPECT_EQ(manifest->author, "Tester");
  EXPECT_EQ(manifest->homepage, "https://example.invalid");
  EXPECT_EQ(manifest->notice, "Set it up first");
  EXPECT_EQ(manifest->notice_url, "https://example.invalid/setup");
  EXPECT_EQ(manifest->order, 42);
  EXPECT_TRUE(manifest->elevated);
  EXPECT_TRUE(manifest->manages_display);
  EXPECT_TRUE(manifest->idle_only);
  EXPECT_TRUE(manifest->restart_after_change);
  EXPECT_TRUE(manifest->default_active);
  EXPECT_TRUE(manifest->uninstall_with_sunshine);
  EXPECT_EQ(manifest->config_section, "video");
  EXPECT_EQ(manifest->scripts.status, "status.ps1");
  EXPECT_FALSE(manifest->builtin);
  EXPECT_EQ(manifest->scripts.install, "install.ps1");
  EXPECT_EQ(manifest->scripts.uninstall, "uninstall.ps1");
  EXPECT_EQ(manifest->scripts.do_script, "do.ps1");
  EXPECT_EQ(manifest->scripts.undo_script, "undo.ps1");
  EXPECT_TRUE(manifest->scripts.connect_script.empty());
  EXPECT_TRUE(manifest->scripts.disconnect_script.empty());

  ASSERT_EQ(manifest->options.size(), 4);
  EXPECT_EQ(manifest->options[0].type, plugins::option_type_e::boolean);
  EXPECT_EQ(manifest->options[1].type, plugins::option_type_e::number);
  EXPECT_EQ(manifest->options[1].description, "Scale");
  EXPECT_EQ(manifest->options[1].min, 1.0);
  EXPECT_EQ(manifest->options[1].max, 8.0);
  EXPECT_EQ(manifest->options[1].step, 1.0);
  EXPECT_EQ(manifest->options[2].type, plugins::option_type_e::string);
  EXPECT_EQ(manifest->options[2].label, "name");
  EXPECT_EQ(manifest->options[3].type, plugins::option_type_e::choice);
  ASSERT_EQ(manifest->options[3].choices.size(), 2);
  EXPECT_EQ(manifest->options[3].choices[0].value, "off");
  EXPECT_EQ(manifest->options[3].choices[0].label, "off");
  EXPECT_EQ(manifest->options[3].choices[1].value, "on");
  EXPECT_EQ(manifest->options[3].choices[1].label, "On");
}

TEST_F(PluginsTest, ParseManifestDerivesOptionDefaults) {
  const json manifest_json = {
    {"id", "defaults"},
    {"options", json::array({
                  {{"id", "flag"}, {"type", "boolean"}},
                  {{"id", "bounded"}, {"type", "number"}, {"min", 3}},
                  {{"id", "unbounded"}, {"type", "number"}},
                  {{"id", "text"}, {"type", "string"}},
                  {{"id", "pick"}, {"type", "choice"}, {"choices", json::array({"b", "a"})}},
                })},
  };
  std::string error;
  const auto manifest = plugins::parse_manifest(manifest_json, builtin_dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->options[0].default_value, false);
  EXPECT_EQ(manifest->options[1].default_value, 3.0);
  EXPECT_EQ(manifest->options[2].default_value, 0.0);
  EXPECT_EQ(manifest->options[3].default_value, "");
  EXPECT_EQ(manifest->options[4].default_value, "b");
}

/**
 * @brief An invalid manifest and the error it should produce.
 */
struct invalid_manifest_t {
  const char *name;  ///< Stable parameter name.
  const char *manifest;  ///< Manifest JSON.
  const char *expected_error;  ///< Text expected in the error.
};

/**
 * @brief Parameterized fixture for rejected manifests.
 */
class InvalidManifestTest: public PluginsTest, public testing::WithParamInterface<invalid_manifest_t> {};

TEST_P(InvalidManifestTest, IsRejected) {
  const auto &param = GetParam();
  write_text(builtin_dir / "exists.ps1", "exit 0\n");
  write_text(builtin_dir / "readme.txt", "");
  std::string error;
  EXPECT_FALSE(plugins::parse_manifest(json::parse(param.manifest), builtin_dir, true, error));
  EXPECT_TRUE(error.contains(param.expected_error)) << error;
}

INSTANTIATE_TEST_SUITE_P(
  Manifests,
  InvalidManifestTest,
  testing::Values(
    invalid_manifest_t {"NotObject", R"([])", "manifest must be an object"},
    invalid_manifest_t {"MissingId", R"({})", "invalid plugin id ''"},
    invalid_manifest_t {"BadId", R"({"id":"Bad Id"})", "invalid plugin id"},
    invalid_manifest_t {"NameNotString", R"({"id":"p","name":1})", "'name' must be a string"},
    invalid_manifest_t {"NoticeNotString", R"({"id":"p","notice":1})", "'notice' must be a string"},
    invalid_manifest_t {"SummaryNotString", R"({"id":"p","summary":1})", "'summary' must be a string"},
    invalid_manifest_t {"NoticeUrlNotHttps", R"({"id":"p","notice":"n","notice_url":"http://example.invalid"})", "'notice_url' must be an https:// address"},
    invalid_manifest_t {"NoticeUrlScript", R"json({"id":"p","notice_url":"javascript:alert(1)"})json", "'notice_url' must be an https:// address"},
    invalid_manifest_t {"OrderNotInteger", R"({"id":"p","order":1.5})", "'order' must be an integer"},
    invalid_manifest_t {"ElevatedNotBoolean", R"({"id":"p","elevated":"yes"})", "'elevated' must be a boolean"},
    invalid_manifest_t {"ManagesDisplayNotBoolean", R"({"id":"p","manages_display":1})", "'manages_display' must be a boolean"},
    invalid_manifest_t {"GamesWithoutLaunch", R"({"id":"p","scripts":{"games":"exists.ps1"}})", "needs a 'launch' script"},
    invalid_manifest_t {"GamesNotString", R"({"id":"p","scripts":{"games":1}})", "'games' must be a string"},
    invalid_manifest_t {"LaunchWaitTooLong", R"({"id":"p","launch_wait":76})", "'launch_wait' must be a whole number from 0 to 75"},
    invalid_manifest_t {"LaunchWaitNotANumber", R"({"id":"p","launch_wait":"5"})", "'launch_wait' must be a whole number from 0 to 75"},
    invalid_manifest_t {"IdleOnlyNotBoolean", R"({"id":"p","idle_only":"yes"})", "'idle_only' must be a boolean"},
    invalid_manifest_t {"RestartAfterChangeNotBoolean", R"({"id":"p","restart_after_change":1})", "'restart_after_change' must be a boolean"},
    invalid_manifest_t {"UninstallWithSunshineNotBoolean", R"({"id":"p","uninstall_with_sunshine":"yes"})", "'uninstall_with_sunshine' must be a boolean"},
    invalid_manifest_t {"DefaultActiveNotBoolean", R"({"id":"p","default_active":1})", "'default_active' must be a boolean"},
    invalid_manifest_t {"UserWritableNotArray", R"({"id":"p","user_writable":"."})", "'user_writable' must be an array"},
    invalid_manifest_t {"UserWritableNotString", R"({"id":"p","user_writable":[1]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableEmpty", R"({"id":"p","user_writable":[""]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableParent", R"({"id":"p","user_writable":[".."]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableTraversal", R"({"id":"p","user_writable":["a/../../b"]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableHidden", R"({"id":"p","user_writable":[".choices"]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableAbsolute", R"({"id":"p","user_writable":["/data"]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableTrailingSlash", R"({"id":"p","user_writable":["data/"]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableBackslash", R"({"id":"p","user_writable":["a\b"]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableDrive", R"({"id":"p","user_writable":["C:data"]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"UserWritableTooLong", R"({"id":"p","user_writable":["aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"]})", "each 'user_writable' entry must be"},
    invalid_manifest_t {"ConfigSectionNotString", R"({"id":"p","config_section":1})", "'config_section' must be a string"},
    invalid_manifest_t {"ConfigSectionUnknown", R"({"id":"p","config_section":"general"})", "'config_section' must be \"input\" or \"video\""},
    invalid_manifest_t {"StatusScriptMissing", R"({"id":"p","scripts":{"status":"missing.ps1"}})", "script 'missing.ps1' does not exist"},
    invalid_manifest_t {"ScriptsNotObject", R"({"id":"p","scripts":[]})", "'scripts' must be an object"},
    invalid_manifest_t {"ScriptNotString", R"({"id":"p","scripts":{"do":1}})", "'do' must be a string"},
    invalid_manifest_t {"ScriptTraversal", R"({"id":"p","scripts":{"do":"../exists.ps1"}})", "must be a .ps1 file"},
    invalid_manifest_t {"ScriptHidden", R"({"id":"p","scripts":{"do":".exists.ps1"}})", "must be a .ps1 file"},
    invalid_manifest_t {"ScriptDrive", R"({"id":"p","scripts":{"do":"C:exists.ps1"}})", "must be a .ps1 file"},
    invalid_manifest_t {"ScriptNotPs1", R"({"id":"p","scripts":{"do":"readme.txt"}})", "must be a .ps1 file"},
    invalid_manifest_t {"ScriptMissing", R"({"id":"p","scripts":{"undo":"missing.ps1"}})", "does not exist"},
    invalid_manifest_t {"OptionsNotArray", R"({"id":"p","options":{}})", "'options' must be an array"},
    invalid_manifest_t {"OptionNotObject", R"({"id":"p","options":[1]})", "each option must be an object"},
    invalid_manifest_t {"OptionIdNotString", R"({"id":"p","options":[{"id":1}]})", "'id' must be a string"},
    invalid_manifest_t {"OptionBadId", R"({"id":"p","options":[{"id":"Bad","type":"string"}]})", "invalid option id"},
    invalid_manifest_t {"OptionTypeNotString", R"({"id":"p","options":[{"id":"o","type":1}]})", "'type' must be a string"},
    invalid_manifest_t {"OptionUnknownType", R"({"id":"p","options":[{"id":"o","type":"color"}]})", "unknown type 'color'"},
    invalid_manifest_t {"OptionLabelNotString", R"({"id":"p","options":[{"id":"o","type":"string","label":1}]})", "'label' must be a string"},
    invalid_manifest_t {"OptionMinNotNumber", R"({"id":"p","options":[{"id":"o","type":"number","min":"1"}]})", "'min' must be a number"},
    invalid_manifest_t {"OptionDefaultOutOfRange", R"({"id":"p","options":[{"id":"o","type":"number","max":2,"default":3}]})", "invalid default"},
    invalid_manifest_t {"OptionDefaultBelowMin", R"({"id":"p","options":[{"id":"o","type":"number","min":2,"default":1}]})", "invalid default"},
    invalid_manifest_t {"OptionDefaultWrongType", R"({"id":"p","options":[{"id":"o","type":"boolean","default":"yes"}]})", "invalid default"},
    invalid_manifest_t {"OptionStringDefaultWrongType", R"({"id":"p","options":[{"id":"o","type":"string","default":1}]})", "invalid default"},
    invalid_manifest_t {"OptionChoiceDefaultUnknown", R"({"id":"p","options":[{"id":"o","type":"choice","choices":["a"],"default":"b"}]})", "invalid default"},
    invalid_manifest_t {"OptionDuplicate", R"({"id":"p","options":[{"id":"o","type":"string"},{"id":"o","type":"string"}]})", "duplicate option id 'o'"},
    invalid_manifest_t {"ApplyScriptNotString", R"({"id":"p","scripts":{"apply":1}})", "'apply' must be a string"},
    invalid_manifest_t {"ApplyScriptMissing", R"({"id":"p","scripts":{"apply":"missing.ps1"}})", "does not exist"},
    invalid_manifest_t {"OptionApplyNotBoolean", R"({"id":"p","scripts":{"apply":"exists.ps1"},"options":[{"id":"o","type":"string","apply":1}]})", "'apply' must be a boolean"},
    invalid_manifest_t {"OptionApplyWithoutScript", R"({"id":"p","options":[{"id":"o","type":"string","apply":true}]})", "has no apply script"},
    invalid_manifest_t {"ChoicesMissing", R"({"id":"p","options":[{"id":"o","type":"choice"}]})", "'choices' must be a non-empty array"},
    invalid_manifest_t {"ChoicesEmpty", R"({"id":"p","options":[{"id":"o","type":"choice","choices":[]}]})", "'choices' must be a non-empty array"},
    invalid_manifest_t {"ChoiceInvalid", R"({"id":"p","options":[{"id":"o","type":"choice","choices":[1]}]})", "each choice must be"},
    invalid_manifest_t {"ChoiceValueMissing", R"({"id":"p","options":[{"id":"o","type":"choice","choices":[{"label":"x"}]}]})", "each choice must be"},
    invalid_manifest_t {"ChoiceLabelNotString", R"({"id":"p","options":[{"id":"o","type":"choice","choices":[{"value":"a","label":1}]}]})", "'label' must be a string"},
    invalid_manifest_t {"ChoiceGroupNotString", R"({"id":"p","options":[{"id":"o","type":"choice","choices":[{"value":"a","group":1}]}]})", "'group' must be a string"},
    invalid_manifest_t {"ChoicesScriptNotString", R"({"id":"p","options":[{"id":"o","type":"choice","choices":["a"],"choices_script":1}]})", "'choices_script' must be a string"},
    invalid_manifest_t {"ChoicesScriptMissing", R"({"id":"p","options":[{"id":"o","type":"choice","choices":["a"],"choices_script":"missing.ps1"}]})", "does not exist"},
    invalid_manifest_t {"ChoicesScriptTraversal", R"({"id":"p","options":[{"id":"o","type":"choice","choices":["a"],"choices_script":"../exists.ps1"}]})", "must be a .ps1 file"},
    invalid_manifest_t {"ChoicesScriptWithoutChoices", R"({"id":"p","options":[{"id":"o","type":"choice","choices_script":"exists.ps1"}]})", "'choices' must be a non-empty array"},
    invalid_manifest_t {"ChoicesScriptOnString", R"({"id":"p","options":[{"id":"o","type":"string","choices_script":"exists.ps1"}]})", "only a choice option can have a 'choices_script'"},
    invalid_manifest_t {"ChoicesScriptDefaultControl", "{\"id\":\"p\",\"options\":[{\"id\":\"o\",\"type\":\"choice\",\"choices\":[\"a\"],\"choices_script\":\"exists.ps1\",\"default\":\"x\\ny\"}]}", "invalid default"}
  ),
  [](const testing::TestParamInfo<invalid_manifest_t> &info) {
    return std::string(info.param.name);
  }
);

TEST_F(PluginsTest, DiscoverFindsValidPluginsInOrder) {
  write_plugin(builtin_dir, "zeta", full_manifest("zeta", 300));
  write_plugin(builtin_dir, "alpha", full_manifest("alpha", 100));
  write_plugin(custom_dir, "beta", {{"id", "beta"}, {"order", 100}});
  write_plugin(custom_dir, "dup", {{"id", "alpha"}});
  write_plugin(custom_dir, "invalid", {{"id", "Not Valid"}});
  write_text(custom_dir / "broken" / "plugin.json", "{not json");
  fs::create_directories(custom_dir / "empty");
  write_text(custom_dir / "file.txt", "");

  const auto manifests = plugins::discover(builtin_dir, custom_dir);
  ASSERT_EQ(manifests.size(), 3);
  EXPECT_EQ(manifests[0].id, "alpha");
  EXPECT_TRUE(manifests[0].builtin);
  EXPECT_EQ(manifests[1].id, "beta");
  EXPECT_FALSE(manifests[1].builtin);
  EXPECT_EQ(manifests[2].id, "zeta");
  EXPECT_TRUE(manifests[0].dir.is_absolute());
}

TEST_F(PluginsTest, DiscoverIgnoresMissingDirectories) {
  EXPECT_TRUE(plugins::discover(root / "missing", "").empty());
}

TEST_F(PluginsTest, NormalizeOptionsMergesDefaults) {
  std::string error;
  const auto manifest = plugins::parse_manifest(full_manifest("p"), write_plugin(builtin_dir, "p", full_manifest("p")), true, error);
  ASSERT_TRUE(manifest);

  const auto result = plugins::normalize_options(*manifest, {{"multiplier", 4}, {"unknown", 1}}, true, error);
  ASSERT_TRUE(result) << error;
  EXPECT_EQ((*result)["multiplier"], 4);
  EXPECT_EQ((*result)["enabled"], true);
  EXPECT_EQ((*result)["name"], "Global");
  EXPECT_EQ((*result)["mode"], "off");
  EXPECT_FALSE(result->contains("unknown"));
}

TEST_F(PluginsTest, NormalizeOptionsStrictRejectsInvalidValues) {
  std::string error;
  const auto manifest = plugins::parse_manifest(full_manifest("p"), write_plugin(builtin_dir, "p", full_manifest("p")), true, error);
  ASSERT_TRUE(manifest);

  EXPECT_FALSE(plugins::normalize_options(*manifest, {{"multiplier", 9}}, true, error));
  EXPECT_EQ(error, "invalid value for option 'multiplier'");
  EXPECT_FALSE(plugins::normalize_options(*manifest, {{"mode", "fast"}}, true, error));
  EXPECT_FALSE(plugins::normalize_options(*manifest, {{"enabled", 1}}, true, error));
  EXPECT_FALSE(plugins::normalize_options(*manifest, {{"multiplier", "2"}}, true, error));
  EXPECT_FALSE(plugins::normalize_options(*manifest, json::array(), true, error));
  EXPECT_EQ(error, "options must be an object");
}

TEST_F(PluginsTest, NormalizeOptionsLenientUsesDefaults) {
  std::string error;
  const auto manifest = plugins::parse_manifest(full_manifest("p"), write_plugin(builtin_dir, "p", full_manifest("p")), true, error);
  ASSERT_TRUE(manifest);

  const auto result = plugins::normalize_options(*manifest, {{"multiplier", 0}, {"mode", "on"}}, false, error);
  ASSERT_TRUE(result);
  EXPECT_EQ((*result)["multiplier"], 2);
  EXPECT_EQ((*result)["mode"], "on");

  const auto from_array = plugins::normalize_options(*manifest, json::array(), false, error);
  ASSERT_TRUE(from_array);
  EXPECT_EQ((*from_array)["multiplier"], 2);
}

TEST(PluginsEnvTest, OptionEnvName) {
  EXPECT_EQ(plugins::option_env_name("fps_multiplier"), "SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER");
  EXPECT_EQ(plugins::option_env_name("a-b.c9"), "SUNSHINE_PLUGIN_OPT_A_B_C9");
}

TEST(PluginsEnvTest, OptionEnvValue) {
  EXPECT_EQ(plugins::option_env_value(true), "true");
  EXPECT_EQ(plugins::option_env_value(false), "false");
  EXPECT_EQ(plugins::option_env_value(4), "4");
  EXPECT_EQ(plugins::option_env_value(-3), "-3");
  EXPECT_EQ(plugins::option_env_value(4.0), "4");
  EXPECT_EQ(plugins::option_env_value(2.5), "2.5");
  EXPECT_EQ(plugins::option_env_value(1e20), "1e+20");
  EXPECT_EQ(plugins::option_env_value("text"), "text");
  EXPECT_EQ(plugins::option_env_value(nullptr), "null");
  EXPECT_EQ(plugins::option_env_value(json::array({1, 2})), "[1,2]");
}

TEST_F(PluginsTest, ScriptEnvGivesAnAbsoluteHelpersPath) {
  std::string error;
  const auto dir = write_plugin(builtin_dir, "p", full_manifest("p"));
  const auto manifest = plugins::parse_manifest(full_manifest("p"), dir, true, error);
  ASSERT_TRUE(manifest);

  // An installed Sunshine finds its bundled plugins relative to its working directory, but scripts run in their own
  auto relative = paths();
  relative.builtin_dir = fs::path("assets") / "plugins";
  const auto env = plugins::script_env(*manifest, {}, relative);
  const fs::path helpers = env.at("SUNSHINE_PLUGIN_HELPERS");
  EXPECT_TRUE(helpers.is_absolute());
  EXPECT_EQ(helpers, fs::absolute(fs::path("assets") / "plugins" / "PluginHelpers.ps1").make_preferred());
}

TEST_F(PluginsTest, ScriptEnvIncludesPathsAndOptions) {
  std::string error;
  const auto dir = write_plugin(builtin_dir, "p", full_manifest("p"));
  const auto manifest = plugins::parse_manifest(full_manifest("p"), dir, true, error);
  ASSERT_TRUE(manifest);

  const auto env = plugins::script_env(*manifest, {{"multiplier", 3}}, paths());
  EXPECT_EQ(env.at("SUNSHINE_PLUGIN_ID"), "p");
  EXPECT_EQ(fs::path(env.at("SUNSHINE_PLUGIN_DIR")), fs::path(dir).make_preferred());
  EXPECT_EQ(fs::path(env.at("SUNSHINE_PLUGIN_DATA_DIR")), fs::path(data_dir / "p").make_preferred());
  EXPECT_EQ(fs::path(env.at("SUNSHINE_PLUGIN_HELPERS")), fs::path(builtin_dir / "PluginHelpers.ps1").make_preferred());
  EXPECT_EQ(env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "3");
  EXPECT_EQ(env.at("SUNSHINE_PLUGIN_OPT_ENABLED"), "true");
  EXPECT_EQ(env.at("SUNSHINE_PLUGIN_OPT_MODE"), "off");
}

TEST_F(PluginsTest, ScriptCommandRunsPowerShellFile) {
  const auto command = plugins::script_command(builtin_dir / "do.ps1");
#ifdef _WIN32
  EXPECT_TRUE(command.starts_with("powershell.exe "));
  EXPECT_TRUE(command.contains("-ExecutionPolicy Bypass"));
#else
  EXPECT_TRUE(command.starts_with("pwsh "));
#endif
  EXPECT_TRUE(command.contains("-NonInteractive"));
  EXPECT_TRUE(command.ends_with("-File \"" + fs::path(builtin_dir / "do.ps1").make_preferred().string() + "\""));
}

TEST_F(PluginsTest, StateRoundTrips) {
  std::unordered_map<std::string, plugins::plugin_state_t> state;
  state["a"] = {true, true, {{"x", 1}}, "1.2.0", "C:/dev/a"};
  state["b"] = {false, false, json::object(), "", "https://example.com/latest.json", {{"tv", {{"active", false}}}}};
  ASSERT_TRUE(plugins::save_state(state_file, state));
  EXPECT_FALSE(fs::exists(state_file.string() + ".tmp"));

  const auto loaded = plugins::load_state(state_file);
  ASSERT_EQ(loaded.size(), 2);
  EXPECT_TRUE(loaded.at("a").installed);
  EXPECT_TRUE(loaded.at("a").active);
  EXPECT_EQ(loaded.at("a").options["x"], 1);
  EXPECT_EQ(loaded.at("a").installed_version, "1.2.0");
  EXPECT_FALSE(loaded.at("b").installed);
  EXPECT_EQ(loaded.at("b").installed_version, "");
  EXPECT_EQ(loaded.at("a").origin, "C:/dev/a");
  EXPECT_EQ(loaded.at("b").origin, "https://example.com/latest.json");
  EXPECT_EQ(loaded.at("a").clients, json::object());
  EXPECT_EQ(loaded.at("b").clients, json::parse(R"({"tv":{"active":false}})"));
}

TEST_F(PluginsTest, LoadStateKeepsOnlyTheInstalledVersionOfInstalledPlugins) {
  write_text(state_file, R"({"plugins":{
    "a":{"installed":true,"installed_version":"2.0"},
    "b":{"installed":false,"installed_version":"2.0"},
    "c":{"installed":true,"installed_version":2},
    "d":{"installed":true}
  }})");
  const auto state = plugins::load_state(state_file);
  EXPECT_EQ(state.at("a").installed_version, "2.0");
  EXPECT_EQ(state.at("b").installed_version, "");
  EXPECT_EQ(state.at("c").installed_version, "");
  EXPECT_EQ(state.at("d").installed_version, "");
}

TEST_F(PluginsTest, NeedsReinstallWhenTheInstalledVersionDiffers) {
  plugins::manifest_t manifest;
  manifest.version = "1.2.3";

  EXPECT_FALSE(plugins::needs_reinstall(manifest, {true, true, json::object(), "1.2.3"}));
  EXPECT_TRUE(plugins::needs_reinstall(manifest, {true, true, json::object(), "1.0.0"}));
  // Downgrades count too
  EXPECT_TRUE(plugins::needs_reinstall(manifest, {true, false, json::object(), "2.0.0"}));
  // Unknown or not installed
  EXPECT_FALSE(plugins::needs_reinstall(manifest, {true, true, json::object(), ""}));
  EXPECT_FALSE(plugins::needs_reinstall(manifest, {false, false, json::object(), "1.0.0"}));
}

TEST_F(PluginsTest, LoadStateHandlesBadInput) {
  EXPECT_TRUE(plugins::load_state(root / "missing.json").empty());

  write_text(state_file, "{not json");
  EXPECT_TRUE(plugins::load_state(state_file).empty());

  write_text(state_file, R"({"other":{}})");
  EXPECT_TRUE(plugins::load_state(state_file).empty());

  write_text(state_file, R"({"plugins":{"a":{"active":true},"b":1,"c":{"installed":true,"options":[1]}}})");
  const auto state = plugins::load_state(state_file);
  ASSERT_EQ(state.size(), 2);
  EXPECT_FALSE(state.at("a").active);
  EXPECT_TRUE(state.at("c").installed);
  EXPECT_TRUE(state.at("c").options.is_object());
  EXPECT_TRUE(state.at("c").options.empty());
}

TEST_F(PluginsTest, SaveStateReportsFailures) {
  // The final path is an existing directory, so the rename fails.
  fs::create_directories(state_file);
  write_text(state_file / "keep", "");
  EXPECT_FALSE(plugins::save_state(state_file, {}));

  // The parent is a file, so the temporary file cannot be created.
  write_text(root / "file", "");
  EXPECT_FALSE(plugins::save_state(root / "file" / "plugins.json", {}));
}

TEST_F(PluginsTest, DefaultPathsUseAssetsAndAppdata) {
  const auto defaults = plugins::default_paths();
  EXPECT_EQ(defaults.builtin_dir.filename(), "plugins");
  EXPECT_EQ(defaults.custom_dir, platf::appdata() / "plugins");
  EXPECT_EQ(defaults.data_dir, platf::appdata() / "plugin-data");
  EXPECT_EQ(defaults.state_file, platf::appdata() / "plugins.json");
  EXPECT_EQ(defaults.updates_dir, platf::appdata() / "plugin-updates");
}

TEST_F(PluginsTest, ListDescribesPlugins) {
  write_plugin(builtin_dir, "full", full_manifest("full"));
  plugins::load(paths());
  EXPECT_EQ(plugins::current_paths().custom_dir, custom_dir);

  const auto list = plugins::list();
  ASSERT_EQ(list.size(), 1);
  const auto &plugin = list[0];
  EXPECT_EQ(plugin["id"], "full");
  EXPECT_EQ(plugin["name"], "Plugin full");
  EXPECT_EQ(plugin["version"], "1.2.3");
  EXPECT_EQ(plugin["builtin"], true);
  EXPECT_EQ(plugin["elevated"], true);
  EXPECT_EQ(plugin["manages_display"], true);
  EXPECT_EQ(plugin["idle_only"], true);
  EXPECT_EQ(plugin["restart_after_change"], true);
  EXPECT_EQ(plugin["default_active"], true);
  EXPECT_EQ(plugin["config_section"], "video");
  EXPECT_EQ(plugin["has_status"], true);
  EXPECT_EQ(plugin["per_stream"], true);
  EXPECT_EQ(plugin["order"], 100);
  EXPECT_EQ(plugin["installed"], false);
  EXPECT_EQ(plugin["active"], false);
  EXPECT_TRUE(plugin["task"].is_null());
  EXPECT_EQ(plugin["config"]["multiplier"], 2);

  const auto &options = plugin["options"];
  ASSERT_EQ(options.size(), 4);
  EXPECT_EQ(options[0]["type"], "boolean");
  EXPECT_EQ(options[1]["type"], "number");
  EXPECT_EQ(options[1]["min"], 1.0);
  EXPECT_EQ(options[1]["max"], 8.0);
  EXPECT_EQ(options[1]["step"], 1.0);
  EXPECT_EQ(options[2]["type"], "string");
  EXPECT_FALSE(options[2].contains("min"));
  EXPECT_EQ(options[3]["type"], "choice");
  EXPECT_EQ(options[3]["choices"][1]["label"], "On");
  EXPECT_FALSE(options[3]["choices"][1].contains("group"));
  EXPECT_EQ(options[3]["dynamic"], false);
}

TEST_F(PluginsTest, ChoicesScriptOptionsAcceptValuesTheScriptCouldList) {
  const auto dir = write_plugin(builtin_dir, "p", choices_manifest("p"));
  write_text(dir / "choices.ps1", "exit 0\n");
  std::string error;
  const auto manifest = plugins::parse_manifest(choices_manifest("p"), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  const auto &option = manifest->options[3];
  EXPECT_EQ(option.choices_script, "choices.ps1");
  EXPECT_EQ(option.choices[1].group, "Fixed");
  EXPECT_TRUE(option.choices[0].group.empty());

  // Values the manifest doesn't list are kept, since the script's list can change
  auto options = plugins::normalize_options(*manifest, {{"mode", "HDR Calibrated.icc"}}, true, error);
  ASSERT_TRUE(options) << error;
  EXPECT_EQ((*options)["mode"], "HDR Calibrated.icc");
  const auto overrides = plugins::normalize_overrides(*manifest, {{"mode", "HDR Calibrated.icc"}}, true, error);
  ASSERT_TRUE(overrides) << error;
  EXPECT_EQ((*overrides)["mode"], "HDR Calibrated.icc");

  // ...unless the script could never list them
  for (const auto &bad : {json(""), json("a\tb"), json(std::string(plugins::MAX_CHOICE_VALUE_LENGTH + 1, 'x')), json(1)}) {
    EXPECT_FALSE(plugins::normalize_options(*manifest, {{"mode", bad}}, true, error)) << bad;
  }

  plugins::load(paths());
  const auto listed = find_plugin(plugins::list(), "p")["options"][3];
  EXPECT_EQ(listed["dynamic"], true);
  EXPECT_EQ(listed["choices"][1]["group"], "Fixed");
}

TEST(PluginsChoicesTest, ScriptChoiceValues) {
  EXPECT_TRUE(plugins::is_valid_script_choice("HDR Calibrated Profile 6-7-2026.icc"));
  EXPECT_TRUE(plugins::is_valid_script_choice("\xC3\xA9t\xC3\xA9"));
  EXPECT_TRUE(plugins::is_valid_script_choice(std::string(plugins::MAX_CHOICE_VALUE_LENGTH, 'x')));
  EXPECT_FALSE(plugins::is_valid_script_choice(""));
  EXPECT_FALSE(plugins::is_valid_script_choice(std::string(plugins::MAX_CHOICE_VALUE_LENGTH + 1, 'x')));
  EXPECT_FALSE(plugins::is_valid_script_choice("a\nb"));
  EXPECT_FALSE(plugins::is_valid_script_choice("a\x7f"));
}

TEST(PluginsChoicesTest, ParseScriptChoicesReadsEntries) {
  std::vector<plugins::choice_t> choices;
  std::string error;
  ASSERT_TRUE(plugins::parse_script_choices(json::parse(R"(["a",{"value":"b","label":"B","group":"G"},{"value":"c"}])"), choices, error)) << error;
  ASSERT_EQ(choices.size(), 3);
  EXPECT_EQ(choices[0].value, "a");
  EXPECT_EQ(choices[0].label, "a");
  EXPECT_EQ(choices[1].label, "B");
  EXPECT_EQ(choices[1].group, "G");
  EXPECT_EQ(choices[2].label, "c");
  EXPECT_TRUE(choices[2].group.empty());

  choices.clear();
  EXPECT_TRUE(plugins::parse_script_choices(json::array(), choices, error));
  EXPECT_TRUE(choices.empty());

  const auto json_out = plugins::choices_json({{"a", "A", ""}, {"b", "B", "G"}});
  EXPECT_EQ(json_out, json::parse(R"([{"value":"a","label":"A"},{"value":"b","label":"B","group":"G"}])"));
}

/**
 * @brief A list a choices script wrote that should be rejected, and the error it should produce.
 */
struct invalid_choices_t {
  const char *name;  ///< Stable parameter name.
  json list;  ///< The list.
  const char *expected_error;  ///< Text expected in the error.
};

/**
 * @brief Parameterized fixture for rejected choices script lists.
 */
class InvalidScriptChoicesTest: public testing::TestWithParam<invalid_choices_t> {};

TEST_P(InvalidScriptChoicesTest, IsRejected) {
  std::vector<plugins::choice_t> choices;
  std::string error;
  EXPECT_FALSE(plugins::parse_script_choices(GetParam().list, choices, error));
  EXPECT_TRUE(error.contains(GetParam().expected_error)) << error;
}

INSTANTIATE_TEST_SUITE_P(
  Lists,
  InvalidScriptChoicesTest,
  testing::Values(
    invalid_choices_t {"NotArray", json::object(), "must be an array"},
    invalid_choices_t {"TooMany", json(std::vector<std::string>(plugins::MAX_SCRIPT_CHOICES + 1, "a")), "more than 1000 choices"},
    invalid_choices_t {"EntryNotString", json::array({1}), "each choice must be"},
    invalid_choices_t {"LabelNotString", json::parse(R"([{"value":"a","label":1}])"), "'label' must be a string"},
    invalid_choices_t {"GroupNotString", json::parse(R"([{"value":"a","group":1}])"), "'group' must be a string"},
    invalid_choices_t {"EmptyValue", json::array({""}), "without control characters"},
    invalid_choices_t {"ControlCharacter", json::array({"a\nb"}), "without control characters"}
  ),
  [](const testing::TestParamInfo<invalid_choices_t> &info) {
    return std::string(info.param.name);
  }
);

/**
 * @brief Fixture with an installed plugin whose `mode` option has a choices script.
 */
class PluginsChoicesScriptTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    plugin_dir = write_plugin(builtin_dir, "p", choices_manifest("p"));
    write_text(plugin_dir / "choices.ps1", "exit 0\n");
    plugins::load(paths());
    std::string error;
    ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
    plugins::wait_for_task();
    calls.clear();
  }

  /**
   * @brief Make the script runner write a list to the choices file, then exit.
   *
   * @param content Text written to the file, or `std::nullopt` to write nothing.
   * @param exit_code Exit code the script returns.
   */
  void script_writes(std::optional<std::string> content, int exit_code = 0) {
    plugins::set_script_runner_for_testing([this, content, exit_code](const std::string &command, bool elevated, const std::map<std::string, std::string> &env, const fs::path &working_dir, const fs::path &log_file, std::stop_token) {
      {
        std::scoped_lock lock {calls_mutex};
        calls.push_back({command, elevated, env, working_dir, log_file});
      }
      if (content) {
        write_text(fs::path(env.at("SUNSHINE_PLUGIN_CHOICES_FILE")), *content);
      }
      return exit_code;
    });
  }

  /**
   * @brief List the choices of the `mode` option.
   *
   * @param choices Receives the choices.
   * @param error Receives the reason when listing fails.
   * @return Outcome of `plugins::list_choices()`.
   */
  static plugins::result_e list_mode(std::vector<plugins::choice_t> &choices, std::string &error) {
    return plugins::list_choices("p", "mode", choices, error);
  }

  fs::path plugin_dir;  ///< Directory of the plugin.
};

TEST_F(PluginsChoicesScriptTest, ListsTheManifestChoicesThenTheScriptChoices) {
  script_writes("\xEF\xBB\xBF" R"([{"value":"on","label":"Repeated"},{"value":"x.icc","label":"X","group":"Installed"},"y.icc"])");
  std::vector<plugins::choice_t> choices;
  std::string error;
  ASSERT_EQ(list_mode(choices, error), plugins::result_e::ok) << error;

  ASSERT_EQ(choices.size(), 4);
  EXPECT_EQ(choices[0].value, "off");
  EXPECT_EQ(choices[1].value, "on");
  EXPECT_EQ(choices[1].label, "On");
  EXPECT_EQ(choices[2].value, "x.icc");
  EXPECT_EQ(choices[2].group, "Installed");
  EXPECT_EQ(choices[3].value, "y.icc");

  ASSERT_EQ(calls.size(), 1);
  const auto &call = calls[0];
  EXPECT_EQ(call.command, plugins::script_command(plugin_dir / "choices.ps1"));
  EXPECT_FALSE(call.elevated);
  EXPECT_EQ(call.working_dir, data_dir / "p");
  EXPECT_EQ(call.log_file, data_dir / "p" / ".choices.log");
  EXPECT_EQ(call.env.at("SUNSHINE_PLUGIN_ID"), "p");
  EXPECT_EQ(call.env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "2");
  EXPECT_EQ(call.env.at("SUNSHINE_PLUGIN_CHOICE_OPTION"), "mode");
  const auto file = fs::path(call.env.at("SUNSHINE_PLUGIN_CHOICES_FILE"));
  EXPECT_EQ(file.parent_path(), data_dir / "p");
  EXPECT_FALSE(fs::exists(file));
  EXPECT_TRUE(read_text(call.log_file).contains("Listing choices for option 'mode'"));

  // Each run writes to its own file
  ASSERT_EQ(list_mode(choices, error), plugins::result_e::ok) << error;
  ASSERT_EQ(calls.size(), 2);
  EXPECT_NE(calls[1].env.at("SUNSHINE_PLUGIN_CHOICES_FILE"), calls[0].env.at("SUNSHINE_PLUGIN_CHOICES_FILE"));
}

TEST_F(PluginsChoicesScriptTest, RejectsRequestsItCannotRun) {
  std::vector<plugins::choice_t> choices;
  std::string error;
  EXPECT_EQ(plugins::list_choices("missing", "mode", choices, error), plugins::result_e::not_found);
  EXPECT_EQ(plugins::list_choices("p", "unknown", choices, error), plugins::result_e::invalid);
  EXPECT_EQ(plugins::list_choices("p", "name", choices, error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no option 'name' with a choices script")) << error;

  plugins::set_session_check_for_testing([] {
    return false;
  },
                                         10ms);
  EXPECT_EQ(list_mode(choices, error), plugins::result_e::unavailable);
  EXPECT_TRUE(error.contains("signed in")) << error;
  plugins::reset_session_check_for_testing();

  ASSERT_EQ(plugins::start_task("p", plugins::action_e::uninstall, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  calls.clear();
  EXPECT_EQ(list_mode(choices, error), plugins::result_e::not_installed);
  EXPECT_TRUE(calls.empty());
  EXPECT_TRUE(choices.empty());
}

/**
 * @brief A choices script run that fails, and the error it should produce.
 */
struct failed_choices_run_t {
  const char *name;  ///< Stable parameter name.
  std::optional<std::string> content;  ///< What the script writes to the choices file, if anything.
  int exit_code;  ///< Exit code of the script.
  const char *expected_error;  ///< Text expected in the error.
};

/**
 * @brief Parameterized fixture for failed choices script runs.
 */
class FailedChoicesRunTest: public PluginsChoicesScriptTest, public testing::WithParamInterface<failed_choices_run_t> {};

TEST_P(FailedChoicesRunTest, IsReported) {
  const auto &param = GetParam();
  script_writes(param.content, param.exit_code);
  std::vector<plugins::choice_t> choices;
  std::string error;
  EXPECT_EQ(list_mode(choices, error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains(param.expected_error)) << error;
  EXPECT_TRUE(choices.empty());
  ASSERT_EQ(calls.size(), 1);
  EXPECT_FALSE(fs::exists(fs::path(calls[0].env.at("SUNSHINE_PLUGIN_CHOICES_FILE"))));
}

INSTANTIATE_TEST_SUITE_P(
  Runs,
  FailedChoicesRunTest,
  testing::Values(
    failed_choices_run_t {"ExitCode", R"(["a"])", 3, "failed with exit code 3"},
    failed_choices_run_t {"NoFile", std::nullopt, 0, "wrote no list"},
    failed_choices_run_t {"InvalidJson", "[", 0, "wrote invalid JSON"},
    failed_choices_run_t {"BadList", R"({"a":1})", 0, "wrote a bad list: the list must be an array"},
    failed_choices_run_t {"TooLarge", std::string(plugins::MAX_CHOICES_FILE_SIZE + 1, ' '), 0, "wrote more than"}
  ),
  [](const testing::TestParamInfo<failed_choices_run_t> &info) {
    return std::string(info.param.name);
  }
);

TEST_F(PluginsChoicesScriptTest, StopsAScriptThatRunsTooLong) {
  plugins::set_choices_timeout_for_testing(50ms);
  std::atomic<bool> stopped {false};
  plugins::set_script_runner_for_testing([&stopped](const std::string &, bool, const std::map<std::string, std::string> &env, const fs::path &, const fs::path &, std::stop_token stop) {
    write_text(fs::path(env.at("SUNSHINE_PLUGIN_CHOICES_FILE")), R"(["a"])");
    while (!stop.stop_requested()) {
      std::this_thread::sleep_for(5ms);
    }
    stopped = true;
    return -1;
  });
  std::vector<plugins::choice_t> choices;
  std::string error;
  EXPECT_EQ(list_mode(choices, error), plugins::result_e::invalid);
  EXPECT_TRUE(stopped);
  EXPECT_TRUE(error.contains("did not finish within 1 seconds")) << error;
  EXPECT_TRUE(choices.empty());
}

TEST_F(PluginsChoicesScriptTest, DoesNotStopAScriptThatFinishesInTime) {
  plugins::set_choices_timeout_for_testing(10s);
  script_writes(R"(["a"])");
  std::vector<plugins::choice_t> choices;
  std::string error;
  const auto start = std::chrono::steady_clock::now();
  ASSERT_EQ(list_mode(choices, error), plugins::result_e::ok) << error;
  EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
  EXPECT_EQ(choices.size(), 3);
}

TEST_F(PluginsTest, ConfigureValidatesRequests) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());

  std::string error;
  EXPECT_EQ(plugins::configure("missing", true, std::nullopt, error), plugins::result_e::not_found);
  EXPECT_EQ(plugins::configure("p", std::nullopt, json {{"multiplier", 99}}, error), plugins::result_e::invalid);
  EXPECT_EQ(plugins::configure("p", true, std::nullopt, error), plugins::result_e::not_installed);
  EXPECT_TRUE(error.contains("must be installed"));

  // Options can be set before the plugin is installed.
  EXPECT_EQ(plugins::configure("p", false, json {{"multiplier", 5}}, error), plugins::result_e::ok);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["config"]["multiplier"], 5);
  EXPECT_EQ(plugins::load_state(state_file).at("p").options["multiplier"], 5);
}

TEST_F(PluginsTest, ParseManifestReadsApplyScriptAndOption) {
  const auto dir = write_plugin(builtin_dir, "p", apply_manifest("p"));
  std::string error;
  const auto manifest = plugins::parse_manifest(apply_manifest("p"), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->scripts.apply, "apply.ps1");
  EXPECT_FALSE(manifest->options[0].apply);
  EXPECT_TRUE(manifest->options[3].apply);
}

TEST_F(PluginsTest, SavingAnApplyOptionRunsTheScriptThenCommits) {
  const auto dir = write_plugin(builtin_dir, "p", apply_manifest("p"));
  plugins::load(paths());
  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  calls.clear();

  int changes = 0;
  plugins::set_change_callback([&changes]() {
    ++changes;
  });

  bool applying = false;
  ASSERT_EQ(plugins::configure("p", std::nullopt, json {{"mode", "on"}, {"multiplier", 5}}, error, &applying), plugins::result_e::ok) << error;
  EXPECT_TRUE(applying);
  plugins::wait_for_task();

  ASSERT_EQ(calls.size(), 1);
  EXPECT_EQ(calls[0].command, plugins::script_command(dir / "apply.ps1"));
  EXPECT_TRUE(calls[0].elevated);
  EXPECT_EQ(calls[0].working_dir, data_dir / "p");
  EXPECT_EQ(calls[0].env.at("SUNSHINE_PLUGIN_OPT_MODE"), "on");
  EXPECT_EQ(calls[0].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "5");

  const auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["config"]["mode"], "on");
  EXPECT_EQ(plugin["config"]["multiplier"], 5);
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["task"], json({{"action", "apply"}, {"status", "succeeded"}, {"exit_code", 0}}));
  EXPECT_EQ(plugins::load_state(state_file).at("p").options["mode"], "on");
  EXPECT_EQ(changes, 1);
  const auto log = plugins::read_log("p");
  ASSERT_TRUE(log);
  EXPECT_TRUE(log->contains("Applying options for Plugin p")) << *log;
}

TEST_F(PluginsTest, FailedApplyKeepsTheOldOptionsUntilRetried) {
  write_plugin(builtin_dir, "p", apply_manifest("p"));
  plugins::load(paths());
  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  int changes = 0;
  plugins::set_change_callback([&changes]() {
    ++changes;
  });

  const json updated {{"mode", "on"}, {"multiplier", 5}};
  runner_exit_code = 3;
  bool applying = false;
  ASSERT_EQ(plugins::configure("p", std::nullopt, updated, error, &applying), plugins::result_e::ok) << error;
  EXPECT_TRUE(applying);
  plugins::wait_for_task();

  auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["config"]["mode"], "off");
  EXPECT_EQ(plugin["config"]["multiplier"], 2);  // an unrelated edit in the same save is held back too
  EXPECT_EQ(plugin["task"]["action"], "apply");
  EXPECT_EQ(plugin["task"]["status"], "failed");
  EXPECT_EQ(plugin["task"]["exit_code"], 3);
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(changes, 0);

  runner_exit_code = 0;
  ASSERT_EQ(plugins::configure("p", std::nullopt, updated, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["config"]["mode"], "on");
  EXPECT_EQ(plugin["config"]["multiplier"], 5);
  EXPECT_EQ(changes, 1);
}

TEST_F(PluginsTest, SavesThatNeedNoApplyAreImmediate) {
  write_plugin(builtin_dir, "p", apply_manifest("p"));
  plugins::load(paths());
  std::string error;
  bool applying = false;

  // Before the install, the install script is what picks up the value.
  ASSERT_EQ(plugins::configure("p", std::nullopt, json {{"mode", "on"}}, error, &applying), plugins::result_e::ok) << error;
  EXPECT_FALSE(applying);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["config"]["mode"], "on");
  EXPECT_TRUE(calls.empty());

  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  calls.clear();

  // The marked option keeps its value.
  ASSERT_EQ(plugins::configure("p", std::nullopt, json {{"mode", "on"}, {"multiplier", 7}}, error, &applying), plugins::result_e::ok) << error;
  EXPECT_FALSE(applying);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["config"]["multiplier"], 7);

  // No options at all.
  ASSERT_EQ(plugins::configure("p", true, std::nullopt, error, &applying), plugins::result_e::ok) << error;
  EXPECT_FALSE(applying);
  EXPECT_TRUE(calls.empty());
}

TEST_F(PluginsTest, ActiveChangeInAnApplyingSaveIsImmediate) {
  write_plugin(builtin_dir, "p", apply_manifest("p"));
  plugins::load(paths());
  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  runner_exit_code = 1;
  ASSERT_EQ(plugins::configure("p", true, json {{"mode", "on"}}, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  const auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["active"], true);
  EXPECT_EQ(plugin["config"]["mode"], "off");
}

TEST_F(PluginsTest, SavesAreRejectedWhileAnApplyCannotStartOrIsRunning) {
  write_plugin(builtin_dir, "p", apply_manifest("p"));
  write_plugin(builtin_dir, "other", full_manifest("other"));
  plugins::load(paths());
  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  std::promise<void> release;
  auto released = release.get_future().share();
  plugins::set_script_runner_for_testing([released](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &, std::stop_token) {
    released.wait();
    return 0;
  });

  bool applying = false;
  ASSERT_EQ(plugins::configure("p", std::nullopt, json {{"mode", "on"}}, error, &applying), plugins::result_e::ok) << error;
  ASSERT_TRUE(applying);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["config"]["mode"], "off");  // not committed yet
  EXPECT_EQ(find_plugin(plugins::list(), "p")["task"]["status"], "running");

  // Another change to the marked option needs the worker that is busy.
  EXPECT_EQ(plugins::configure("p", std::nullopt, json {{"mode", "on"}, {"multiplier", 3}}, error), plugins::result_e::busy);
  EXPECT_EQ(error, "another plugin operation is still running");
  // The running script's options would overwrite any other save of this plugin.
  EXPECT_EQ(plugins::configure("p", std::nullopt, json {{"mode", "off"}, {"multiplier", 3}}, error), plugins::result_e::busy);
  EXPECT_TRUE(error.contains("still being applied")) << error;

  // Neither limit applies to switching the plugin off or to saving another plugin.
  EXPECT_EQ(plugins::configure("p", false, std::nullopt, error), plugins::result_e::ok) << error;
  EXPECT_EQ(plugins::configure("other", std::nullopt, json {{"multiplier", 4}}, error), plugins::result_e::ok) << error;
  EXPECT_EQ(find_plugin(plugins::list(), "other")["config"]["multiplier"], 4);

  release.set_value();
  plugins::wait_for_task();
  EXPECT_EQ(find_plugin(plugins::list(), "p")["config"]["mode"], "on");
}

TEST_F(PluginsTest, InstallActivateAndUninstall) {
  const auto dir = write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  ASSERT_EQ(calls.size(), 1);
  EXPECT_EQ(calls[0].command, plugins::script_command(dir / "install.ps1"));
  EXPECT_TRUE(calls[0].elevated);
  EXPECT_EQ(calls[0].working_dir, data_dir / "p");
  EXPECT_EQ(calls[0].log_file, data_dir / "p.log");
  EXPECT_EQ(calls[0].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "2");
  EXPECT_TRUE(fs::is_directory(data_dir / "p"));

  auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["task"]["action"], "install");
  EXPECT_EQ(plugin["task"]["status"], "succeeded");
  EXPECT_EQ(plugin["task"]["exit_code"], 0);

  const auto log = plugins::read_log("p");
  ASSERT_TRUE(log);
  EXPECT_TRUE(log->contains("Installing Plugin p 1.2.3"));
  EXPECT_TRUE(log->contains("Completed (exit code 0)"));

  ASSERT_EQ(plugins::configure("p", true, std::nullopt, error), plugins::result_e::ok);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["active"], true);

  ASSERT_EQ(plugins::start_task("p", plugins::action_e::uninstall, error), plugins::result_e::ok);
  plugins::wait_for_task();
  ASSERT_EQ(calls.size(), 2);
  EXPECT_EQ(calls[1].command, plugins::script_command(dir / "uninstall.ps1"));
  EXPECT_FALSE(fs::exists(data_dir / "p"));

  plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], false);
  EXPECT_EQ(plugin["active"], false);
  EXPECT_EQ(plugin["task"]["action"], "uninstall");
  EXPECT_EQ(plugin["task"]["status"], "succeeded");

  const auto state = plugins::load_state(state_file);
  EXPECT_FALSE(state.at("p").installed);
  EXPECT_FALSE(state.at("p").active);
}

TEST_F(PluginsTest, InstallCanActivateAndNotifies) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());
  int changes = 0;
  plugins::set_change_callback([&changes]() {
    // The registry must be usable from the callback.
    EXPECT_EQ(plugins::list().size(), 1);
    ++changes;
  });

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error, true), plugins::result_e::ok);
  plugins::wait_for_task();
  auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["active"], true);
  EXPECT_TRUE(plugins::load_state(state_file).at("p").active);
  EXPECT_EQ(changes, 1);

  // Activation only applies to installs.
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::uninstall, error, true), plugins::result_e::ok);
  plugins::wait_for_task();
  plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], false);
  EXPECT_EQ(plugin["active"], false);
  EXPECT_EQ(changes, 2);
}

TEST_F(PluginsTest, InstallWithoutActivateLeavesPluginInactive) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();
  const auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["active"], false);
}

TEST_F(PluginsTest, FailedInstallDoesNotActivateOrNotify) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());
  runner_exit_code = 2;
  int changes = 0;
  plugins::set_change_callback([&changes]() {
    ++changes;
  });

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error, true), plugins::result_e::ok);
  plugins::wait_for_task();
  const auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], false);
  EXPECT_EQ(plugin["active"], false);
  EXPECT_EQ(changes, 0);
}

TEST_F(PluginsTest, FailedInstallLeavesPluginUninstalled) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());
  runner_exit_code = 3;

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();

  const auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], false);
  EXPECT_EQ(plugin["task"]["status"], "failed");
  EXPECT_EQ(plugin["task"]["exit_code"], 3);
  EXPECT_TRUE(plugins::read_log("p")->contains("Failed (exit code 3)"));
}

TEST_F(PluginsTest, FailedUninstallDeactivatesButKeepsInstalled) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());
  runner_exit_code = 1;

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::uninstall, error), plugins::result_e::ok);
  // The plugin is deactivated as soon as the uninstall starts.
  EXPECT_FALSE(plugins::load_state(state_file).at("p").active);
  plugins::wait_for_task();

  const auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["active"], false);
  EXPECT_EQ(plugin["task"]["status"], "failed");
}

TEST_F(PluginsTest, PluginWithoutScriptsInstallsWithoutRunning) {
  write_plugin(custom_dir, "bare", {{"id", "bare"}});
  plugins::load(paths());

  std::string error;
  ASSERT_EQ(plugins::start_task("bare", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();
  EXPECT_TRUE(calls.empty());
  EXPECT_EQ(find_plugin(plugins::list(), "bare")["installed"], true);
}

TEST(PluginsPerStreamTest, OnlyPluginsThatDoSomethingForAStreamArePerStream) {
  plugins::manifest_t manifest {};
  manifest.scripts.install = "install.ps1";
  manifest.scripts.uninstall = "uninstall.ps1";
  manifest.scripts.status = "status.ps1";
  EXPECT_FALSE(plugins::per_stream(manifest));  // Like a plugin that installs a driver

  for (auto *script : {&manifest.scripts.do_script, &manifest.scripts.undo_script, &manifest.scripts.connect_script, &manifest.scripts.disconnect_script}) {
    *script = "s.ps1";
    EXPECT_TRUE(plugins::per_stream(manifest));
    script->clear();
  }

  manifest.client_commands.push_back({});
  EXPECT_TRUE(plugins::per_stream(manifest));
  manifest.client_commands.clear();

  manifest.manages_display = true;
  EXPECT_TRUE(plugins::per_stream(manifest));
}

TEST_F(PluginsTest, IdleOnlyPluginWaitsForStreamsToEnd) {
  auto manifest = full_manifest("driver");
  manifest["actions"] = json::array({{{"id", "check"}, {"script", "do.ps1"}}});
  write_plugin(builtin_dir, "driver", manifest);
  auto other = full_manifest("other");
  other.erase("idle_only");
  write_plugin(builtin_dir, "other", other);
  plugins::load(paths());
  EXPECT_TRUE(plugins::idle_only("driver"));
  EXPECT_FALSE(plugins::idle_only("other"));
  EXPECT_FALSE(plugins::idle_only("missing"));

  bool streaming = true;
  plugins::set_stream_check([&streaming]() {
    return streaming;
  });

  // Only the plugin that asks for it waits, and only for install and uninstall
  std::string error;
  EXPECT_EQ(plugins::start_task("driver", plugins::action_e::install, error), plugins::result_e::busy);
  EXPECT_NE(error.find("while a stream is running"), std::string::npos) << error;
  EXPECT_EQ(plugins::start_task("driver", plugins::action_e::uninstall, error), plugins::result_e::busy);
  ASSERT_EQ(plugins::start_task("other", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  streaming = false;
  ASSERT_EQ(plugins::start_task("driver", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_EQ(find_plugin(plugins::list(), "driver")["installed"], true);

  streaming = true;
  ASSERT_EQ(plugins::start_task("driver", plugins::action_e::run, error, false, "check"), plugins::result_e::ok) << error;
  plugins::wait_for_task();
}

TEST_F(PluginsTest, StartTaskRejectsUnknownAndConcurrentRequests) {
  write_plugin(builtin_dir, "a", full_manifest("a"));
  write_plugin(builtin_dir, "b", full_manifest("b"));
  plugins::load(paths());

  std::string error;
  EXPECT_EQ(plugins::start_task("missing", plugins::action_e::install, error), plugins::result_e::not_found);

  std::promise<void> release;
  auto released = release.get_future().share();
  plugins::set_script_runner_for_testing([released](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &, std::stop_token) {
    released.wait();
    return 0;
  });

  ASSERT_EQ(plugins::start_task("a", plugins::action_e::install, error), plugins::result_e::ok);
  EXPECT_EQ(find_plugin(plugins::list(), "a")["task"]["status"], "running");
  EXPECT_EQ(plugins::start_task("b", plugins::action_e::install, error), plugins::result_e::busy);
  EXPECT_EQ(error, "another plugin operation is still running");

  release.set_value();
  // Wait for the task to report completion without joining it, so the next start joins the finished worker.
  for (int i = 0; i < 500 && find_plugin(plugins::list(), "a")["task"]["status"] == "running"; ++i) {
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_EQ(find_plugin(plugins::list(), "a")["task"]["status"], "succeeded");
  EXPECT_EQ(plugins::start_task("b", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();
  EXPECT_EQ(find_plugin(plugins::list(), "b")["installed"], true);
}

TEST_F(PluginsTest, PrepCmdsIncludeActivePluginsInOrder) {
  const auto second = write_plugin(builtin_dir, "second", full_manifest("second", 200));
  const auto first = write_plugin(custom_dir, "first", {
                                                         {"id", "first"},
                                                         {"order", 100},
                                                         {"scripts", {{"do", "do.ps1"}}},
                                                       });
  write_plugin(builtin_dir, "inactive", full_manifest("inactive", 50));
  write_plugin(builtin_dir, "noscripts", {{"id", "noscripts"}});
  write_plugin(builtin_dir, "excluded", full_manifest("excluded", 10));
  write_text(state_file, R"({"plugins":{
    "first":{"installed":true,"active":true},
    "second":{"installed":true,"active":true,"options":{"multiplier":4}},
    "inactive":{"installed":true,"active":false},
    "noscripts":{"installed":true,"active":true},
    "excluded":{"installed":true,"active":true}
  }})");
  plugins::load(paths());

  const auto cmds = plugins::prep_cmds({"excluded"});
  ASSERT_EQ(cmds.size(), 2);
  EXPECT_EQ(cmds[0].do_cmd, plugins::script_command(first / "do.ps1"));
  EXPECT_TRUE(cmds[0].undo_cmd.empty());
  EXPECT_FALSE(cmds[0].elevated);
  EXPECT_EQ(cmds[0].env.at("SUNSHINE_PLUGIN_ID"), "first");

  EXPECT_EQ(cmds[1].do_cmd, plugins::script_command(second / "do.ps1"));
  EXPECT_EQ(cmds[1].undo_cmd, plugins::script_command(second / "undo.ps1"));
  EXPECT_TRUE(cmds[1].elevated);
  EXPECT_EQ(cmds[1].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "4");
  EXPECT_EQ(fs::path(cmds[1].env.at("SUNSHINE_PLUGIN_DATA_DIR")), fs::path(data_dir / "second").make_preferred());
  EXPECT_EQ(fs::path(cmds[1].env.at("SUNSHINE_PLUGIN_HELPERS")), fs::path(builtin_dir / "PluginHelpers.ps1").make_preferred());
  EXPECT_EQ(fs::path(cmds[1].log_file), data_dir / "second.log");  // The output goes to the plugin's log
  EXPECT_EQ(cmds[1].timeout, plugins::stream_script_timeout);

  EXPECT_EQ(plugins::prep_cmds({}).size(), 3);
}

/**
 * @brief Fixture with two plugins that set up the display, `manager` active and `virtual` installed but inactive.
 */
class DisplayConflictTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    write_plugin(builtin_dir, "manager", {{"id", "manager"}, {"order", 10}, {"manages_display", true}});
    write_plugin(builtin_dir, "virtual", {{"id", "virtual"}, {"order", 20}, {"manages_display", true}, {"scripts", {{"install", "install.ps1"}}}});
    write_plugin(builtin_dir, "plain", {{"id", "plain"}, {"order", 30}});
    write_text(state_file, R"({"plugins":{
      "manager":{"installed":true,"active":true},
      "virtual":{"installed":true,"active":false},
      "plain":{"installed":true,"active":false}
    }})");
    plugins::load(paths());
  }

  /**
   * @brief Applications covering each case: no exclusions, the other plugin excluded, this one excluded.
   *
   * @return Contents of an apps.json.
   */
  static json apps() {
    return json::parse(R"({"env":{},"apps":[
      {"name":"Desktop"},
      {"name":"Game","exclude-plugins":["plain"]},
      {"name":"NoManager","exclude-plugins":["manager"]},
      {"name":"NoVirtual","exclude-plugins":["virtual"]}
    ]})");
  }
};

TEST_F(DisplayConflictTest, ExcludesThePluginWhereAnotherSetsUpTheDisplay) {
  auto tree = apps();
  EXPECT_EQ(plugins::exclude_display_conflicts("virtual", tree), (std::vector<std::string> {"Desktop", "Game"}));
  EXPECT_EQ(tree["apps"][0]["exclude-plugins"], json({"virtual"}));
  EXPECT_EQ(tree["apps"][1]["exclude-plugins"], json({"plain", "virtual"}));
  EXPECT_EQ(tree["apps"][2]["exclude-plugins"], json({"manager"}));
  EXPECT_EQ(tree["apps"][3]["exclude-plugins"], json({"virtual"}));
}

TEST_F(DisplayConflictTest, LeavesAppsAloneWithoutAnotherActiveDisplayPlugin) {
  auto tree = apps();
  const auto original = tree;
  EXPECT_TRUE(plugins::exclude_display_conflicts("plain", tree).empty());
  EXPECT_TRUE(plugins::exclude_display_conflicts("missing", tree).empty());
  // The other plugin that sets up the display, "virtual", isn't active
  EXPECT_TRUE(plugins::exclude_display_conflicts("manager", tree).empty());
  EXPECT_EQ(tree, original);

  json not_apps = json::array();
  EXPECT_TRUE(plugins::exclude_display_conflicts("virtual", not_apps).empty());
  json bad_entries = json::parse(R"({"apps":[1,{"name":"Bad","exclude-plugins":"manager"}]})");
  EXPECT_EQ(plugins::exclude_display_conflicts("virtual", bad_entries), (std::vector<std::string> {"Bad"}));
  EXPECT_EQ(bad_entries["apps"][1]["exclude-plugins"], json({"virtual"}));
}

TEST_F(DisplayConflictTest, ActivatingCallsTheCallbackOnceAndListsTheApps) {
  std::vector<std::string> activated;
  plugins::set_activation_callback([&activated](const std::string &id) {
    activated.push_back(id);
    return std::vector<std::string> {"Desktop"};
  });

  std::string error;
  ASSERT_EQ(plugins::configure("virtual", true, std::nullopt, error), plugins::result_e::ok) << error;
  EXPECT_EQ(activated, std::vector<std::string> {"virtual"});
  EXPECT_EQ(find_plugin(plugins::list(), "virtual")["display_exclusions"], json({"Desktop"}));

  // Already active: saving again doesn't exclude anything more
  ASSERT_EQ(plugins::configure("virtual", true, std::nullopt, error), plugins::result_e::ok) << error;
  EXPECT_EQ(activated.size(), 1);

  ASSERT_EQ(plugins::configure("virtual", false, std::nullopt, error), plugins::result_e::ok) << error;
  EXPECT_EQ(find_plugin(plugins::list(), "virtual")["display_exclusions"], json::array());
}

TEST_F(DisplayConflictTest, NothingChangedListsNoApps) {
  plugins::set_activation_callback([](const std::string &) {
    return std::vector<std::string> {};
  });
  std::string error;
  ASSERT_EQ(plugins::configure("virtual", true, std::nullopt, error), plugins::result_e::ok) << error;
  EXPECT_EQ(find_plugin(plugins::list(), "virtual")["display_exclusions"], json::array());
}

TEST_F(DisplayConflictTest, InstallingWithActivateListsTheAppsWhenItFinishes) {
  write_text(state_file, R"({"plugins":{"manager":{"installed":true,"active":true}}})");
  plugins::load(paths());
  plugins::set_activation_callback([](const std::string &id) {
    return id == "virtual" ? std::vector<std::string> {"Desktop", "Game"} : std::vector<std::string> {};
  });

  std::string error;
  ASSERT_EQ(plugins::start_task("virtual", plugins::action_e::install, error, true), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  const auto plugin = find_plugin(plugins::list(), "virtual");
  EXPECT_EQ(plugin["task"]["status"], "succeeded");
  EXPECT_TRUE(plugin["active"].get<bool>());
  EXPECT_EQ(plugin["display_exclusions"], json({"Desktop", "Game"}));

  // Uninstalling forgets them
  ASSERT_EQ(plugins::start_task("virtual", plugins::action_e::uninstall, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_EQ(find_plugin(plugins::list(), "virtual")["display_exclusions"], json::array());
}

TEST_F(DisplayConflictTest, InstallingWithoutActivatingCallsNothing) {
  write_text(state_file, R"({"plugins":{"manager":{"installed":true,"active":true}}})");
  plugins::load(paths());
  bool called = false;
  plugins::set_activation_callback([&called](const std::string &) {
    called = true;
    return std::vector<std::string> {};
  });

  std::string error;
  ASSERT_EQ(plugins::start_task("virtual", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_FALSE(called);
  EXPECT_EQ(find_plugin(plugins::list(), "virtual")["task"]["status"], "succeeded");
}

TEST_F(DisplayConflictTest, ProcessUpdatesTheAppsFile) {
  std::string error;
  ASSERT_EQ(plugins::configure("virtual", true, std::nullopt, error), plugins::result_e::ok) << error;

  const auto apps_file = root / "apps.json";
  write_text(apps_file, apps().dump());
  EXPECT_EQ(proc::exclude_display_conflicts("virtual", apps_file.string()), (std::vector<std::string> {"Desktop", "Game"}));
  const auto saved = json::parse(read_text(apps_file));
  EXPECT_EQ(saved["apps"][0]["exclude-plugins"], json({"virtual"}));

  // Nothing left to change, a plugin that doesn't set up the display, and an unreadable file change nothing
  EXPECT_TRUE(proc::exclude_display_conflicts("virtual", apps_file.string()).empty());
  EXPECT_TRUE(proc::exclude_display_conflicts("plain", apps_file.string()).empty());
  write_text(apps_file, "not json");
  EXPECT_TRUE(proc::exclude_display_conflicts("virtual", apps_file.string()).empty());
}

TEST(PluginsErrorSummaryTest, PowerShellErrorIsTheLineBeforeItsLocation) {
  const auto log = "Found RTSS 7.3.7\n\nCompleted (exit code 0)\n\n"
                   "[2026-11-16 18:30:00] Do Cmd for Virtual Display\n"
                   "[RTSS profile Global] FPS limit 0/1\n"
                   "Failed to set FramerateLimitDenominator on RTSS profile 'Global'\n"
                   "At D:\\Sunshine\\assets\\plugins\\rtss-limit\\rtss.ps1:111 char:13\n"
                   "+             throw \"Failed to set FramerateLimitDenominator\"\n"
                   "    + CategoryInfo          : OperationStopped\n"s;
  EXPECT_EQ(plugins::error_summary(log), "Failed to set FramerateLimitDenominator on RTSS profile 'Global'");
}

TEST(PluginsErrorSummaryTest, HandlesWindowsLineEndingsAndIndentedErrors) {
  const auto log = "[2026-11-16 18:35:25] Do Cmd for Desktop\r\n"
                   "  Set-ItemProperty : Requested registry access is not allowed.  \r\n"
                   "At D:\\common.ps1:46 char:5\r\n"s;
  EXPECT_EQ(plugins::error_summary(log), "Set-ItemProperty : Requested registry access is not allowed.");
}

TEST(PluginsErrorSummaryTest, WithoutAPowerShellErrorTheLastLineIsUsed) {
  // A task log starts with its heading, and Sunshine ends it with the exit code
  EXPECT_EQ(plugins::error_summary("Installing Plugin 1.0\nDownloading\nThe driver install failed\n\nFailed (exit code 1)\n"), "The driver install failed");
  EXPECT_EQ(plugins::error_summary("[2026-11-16 18:30:00] Undo Cmd for Desktop\nstep one\nstep two\n"), "step two");
}

TEST(PluginsErrorSummaryTest, EmptyWhenTheRunPrintedNothing) {
  EXPECT_EQ(plugins::error_summary(""), "");
  EXPECT_EQ(plugins::error_summary("Installing Plugin 1.0\n\nFailed (exit code 1)\n"), "");
  EXPECT_EQ(plugins::error_summary("old error\n[2026-11-16 18:30:00] Do Cmd for Desktop\n"), "");
  // An error location with nothing before it in the run
  EXPECT_EQ(plugins::error_summary("[2026-11-16 18:30:00] Do Cmd for Desktop\nAt C:\\x.ps1:1 char:1\n"), "At C:\\x.ps1:1 char:1");
}

TEST(PluginsErrorSummaryTest, LongErrorsAreShortened) {
  const auto summary = plugins::error_summary("Installing Plugin 1.0\n" + std::string(300, 'e') + "\n");
  EXPECT_EQ(summary.size(), 200);
  EXPECT_TRUE(summary.ends_with("..."));
}

TEST_F(PluginsTest, LogErrorSummaryReadsTheLogFile) {
  write_text(root / "p.log", "Installing Plugin p 1.0\nbad things\n\nFailed (exit code 2)\n");
  EXPECT_EQ(plugins::log_error_summary(root / "p.log"), "bad things");
  EXPECT_EQ(plugins::log_error_summary(root / "missing.log"), "");
}

TEST_F(PluginsTest, PluginNameFallsBackToTheId) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());
  EXPECT_EQ(plugins::plugin_name("p"), "Plugin p");
  EXPECT_EQ(plugins::plugin_name("missing"), "missing");
}

TEST_F(PluginsTest, DisplayPluginIsFirstActiveManagingPlugin) {
  write_plugin(builtin_dir, "plain", {{"id", "plain"}, {"order", 5}});
  write_plugin(builtin_dir, "excluded", {{"id", "excluded"}, {"name", "Excluded"}, {"order", 10}, {"manages_display", true}});
  write_plugin(builtin_dir, "inactive", {{"id", "inactive"}, {"order", 20}, {"manages_display", true}});
  write_plugin(builtin_dir, "uninstalled", {{"id", "uninstalled"}, {"order", 30}, {"manages_display", true}});
  write_plugin(builtin_dir, "display", {{"id", "display"}, {"name", "Display"}, {"order", 40}, {"manages_display", true}});
  write_plugin(builtin_dir, "later", {{"id", "later"}, {"name", "Later"}, {"order", 50}, {"manages_display", true}});
  write_text(state_file, R"({"plugins":{
    "plain":{"installed":true,"active":true},
    "excluded":{"installed":true,"active":true},
    "inactive":{"installed":true,"active":false},
    "uninstalled":{"installed":false,"active":true},
    "display":{"installed":true,"active":true},
    "later":{"installed":true,"active":true}
  }})");
  plugins::load(paths());

  EXPECT_EQ(plugins::display_plugin({}), "Excluded");
  EXPECT_EQ(plugins::display_plugin({"excluded"}), "Display");
  EXPECT_EQ(plugins::display_plugin({"excluded", "display"}), "Later");
  EXPECT_EQ(plugins::display_plugin({"excluded", "display", "later"}), "");
}

TEST_F(PluginsTest, ParsesConnectAndDisconnectScripts) {
  const json node = {{"id", "c"}, {"scripts", {{"connect", "resume.ps1"}, {"disconnect", "leave.ps1"}}}};
  const auto dir = write_plugin(builtin_dir, "c", node);
  std::string error;
  const auto manifest = plugins::parse_manifest(node, dir, false, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->scripts.connect_script, "resume.ps1");
  EXPECT_EQ(manifest->scripts.disconnect_script, "leave.ps1");
}

TEST_F(PluginsTest, ParallelAppliesToDoAndUndoScriptsOnly) {
  auto manifest = full_manifest("par");
  manifest["parallel"] = true;
  manifest["scripts"]["connect"] = "resume.ps1";
  write_plugin(builtin_dir, "par", manifest);
  write_text(state_file, R"({"plugins":{"par":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto cmds = plugins::prep_cmds({});
  ASSERT_EQ(cmds.size(), 2);
  EXPECT_EQ(cmds[0].type, config::prep_cmd_t::type_e::app);
  EXPECT_TRUE(cmds[0].parallel);
  EXPECT_EQ(cmds[1].type, config::prep_cmd_t::type_e::connect);
  EXPECT_FALSE(cmds[1].parallel);
}

TEST_F(PluginsTest, PluginsRunInTurnUnlessParallel) {
  const auto dir = write_plugin(builtin_dir, "p", {{"id", "p"}});
  std::string error;
  const auto manifest = plugins::parse_manifest({{"id", "p"}}, dir, false, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_FALSE(manifest->parallel);

  EXPECT_FALSE(plugins::parse_manifest({{"id", "p"}, {"parallel", "yes"}}, dir, false, error));
  EXPECT_EQ(error, "'parallel' must be a boolean");
}

TEST_F(PluginsTest, RejectsMissingConnectScript) {
  const auto dir = write_plugin(builtin_dir, "c", {{"id", "c"}});
  std::string error;
  EXPECT_FALSE(plugins::parse_manifest({{"id", "c"}, {"scripts", {{"connect", "missing.ps1"}}}}, dir, false, error));
  EXPECT_EQ(error, "script 'missing.ps1' does not exist");
}

TEST_F(PluginsTest, PrepCmdsAddConnectCommandsAfterAppCommands) {
  auto both_manifest = full_manifest("both");
  both_manifest["scripts"]["connect"] = "resume.ps1";
  const auto both = write_plugin(builtin_dir, "both", both_manifest);
  const auto resume_only = write_plugin(builtin_dir, "resume-only", {
                                                                       {"id", "resume-only"},
                                                                       {"order", 300},
                                                                       {"scripts", {{"disconnect", "leave.ps1"}}},
                                                                     });
  write_text(state_file, R"({"plugins":{
    "both":{"installed":true,"active":true,"options":{"multiplier":3}},
    "resume-only":{"installed":true,"active":true}
  }})");
  plugins::load(paths());

  const auto cmds = plugins::prep_cmds({});
  ASSERT_EQ(cmds.size(), 3);
  EXPECT_EQ(cmds[0].type, config::prep_cmd_t::type_e::app);
  EXPECT_EQ(cmds[0].do_cmd, plugins::script_command(both / "do.ps1"));

  EXPECT_EQ(cmds[1].type, config::prep_cmd_t::type_e::connect);
  EXPECT_EQ(cmds[1].do_cmd, plugins::script_command(both / "resume.ps1"));
  EXPECT_TRUE(cmds[1].undo_cmd.empty());
  EXPECT_TRUE(cmds[1].elevated);
  EXPECT_EQ(cmds[1].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "3");

  EXPECT_EQ(cmds[2].type, config::prep_cmd_t::type_e::connect);
  EXPECT_TRUE(cmds[2].do_cmd.empty());
  EXPECT_EQ(cmds[2].undo_cmd, plugins::script_command(resume_only / "leave.ps1"));
  EXPECT_EQ(cmds[2].env.at("SUNSHINE_PLUGIN_ID"), "resume-only");
}

TEST_F(PluginsTest, InstallSucceedsWhenLogCannotBeWritten) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  fs::create_directories(data_dir / "p.log");
  plugins::load(paths());

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();
  EXPECT_EQ(find_plugin(plugins::list(), "p")["installed"], true);
  EXPECT_EQ(plugins::read_log("p"), "");
}

TEST_F(PluginsTest, InitLoadsDefaultPaths) {
  auto guard = plugins::init();
  ASSERT_TRUE(guard);
  const auto loaded = plugins::current_paths();
  const auto defaults = plugins::default_paths();
  EXPECT_EQ(loaded.builtin_dir, defaults.builtin_dir);
  EXPECT_EQ(loaded.custom_dir, defaults.custom_dir);
  EXPECT_EQ(loaded.data_dir, defaults.data_dir);
  EXPECT_EQ(loaded.state_file, defaults.state_file);
  guard.reset();
}

TEST_F(PluginsTest, ReadLogHandlesMissingPluginsAndLogs) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());
  EXPECT_FALSE(plugins::read_log("missing"));
  EXPECT_EQ(plugins::read_log("p"), "");
}

TEST_F(PluginsTest, RescanFindsNewPluginsAndKeepsState) {
  write_plugin(builtin_dir, "a", full_manifest("a"));
  write_text(state_file, R"({"plugins":{"a":{"installed":true,"active":true}}})");
  plugins::load(paths());
  EXPECT_EQ(plugins::list().size(), 1);

  write_plugin(custom_dir, "b", {{"id", "b"}});
  plugins::rescan();
  const auto list = plugins::list();
  ASSERT_EQ(list.size(), 2);
  EXPECT_EQ(find_plugin(list, "a")["active"], true);
  EXPECT_FALSE(find_plugin(list, "b").is_null());
}

TEST_F(PluginsTest, ParseAddsPluginCommandsBeforeGlobalCommands) {
  const auto dir = write_plugin(builtin_dir, "p", full_manifest("p"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto saved_prep_cmds = config::sunshine.prep_cmds;
  config::sunshine.prep_cmds.clear();
  config::sunshine.prep_cmds.emplace_back("global-do", "global-undo", false);

  const auto apps_file = root / "apps.json";
  write_text(apps_file, R"({"env":{},"apps":[
    {"name":"Default"},
    {"name":"Excluded","exclude-plugins":["p"]},
    {"name":"NoGlobal","exclude-global-prep-cmd":true,"prep-cmd":[{"do":"app-do"}]}
  ]})");
  auto proc = proc::parse(apps_file.string());
  config::sunshine.prep_cmds = saved_prep_cmds;
  ASSERT_TRUE(proc);

  const auto &apps = proc->get_apps();
  ASSERT_EQ(apps.size(), 3);

  ASSERT_EQ(apps[0].prep_cmds.size(), 2);
  EXPECT_EQ(apps[0].prep_cmds[0].do_cmd, plugins::script_command(dir / "do.ps1"));
  EXPECT_EQ(apps[0].prep_cmds[0].env.at("SUNSHINE_PLUGIN_ID"), "p");
  EXPECT_EQ(apps[0].prep_cmds[1].do_cmd, "global-do");
  EXPECT_TRUE(apps[0].prep_cmds[1].env.empty());

  ASSERT_EQ(apps[1].prep_cmds.size(), 1);
  EXPECT_EQ(apps[1].prep_cmds[0].do_cmd, "global-do");

  ASSERT_EQ(apps[2].prep_cmds.size(), 2);
  EXPECT_EQ(apps[2].prep_cmds[0].env.at("SUNSHINE_PLUGIN_ID"), "p");
  EXPECT_EQ(apps[2].prep_cmds[1].do_cmd, "app-do");

  // The plugin manages the display for every application that does not exclude it
  EXPECT_EQ(apps[0].display_plugin, "Plugin p");
  EXPECT_EQ(apps[1].display_plugin, "");
  EXPECT_EQ(proc->get_display_plugin(std::stoi(apps[0].id)), "Plugin p");
  EXPECT_EQ(proc->get_display_plugin(std::stoi(apps[1].id)), "");
  EXPECT_EQ(proc->get_display_plugin(-1), "");
}

TEST_F(PluginsTest, ParseRoutesPluginConnectCommandsToConnectCommands) {
  auto manifest = full_manifest("p");
  manifest["scripts"]["connect"] = "resume.ps1";
  const auto dir = write_plugin(builtin_dir, "p", manifest);
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto saved_prep_cmds = config::sunshine.prep_cmds;
  config::sunshine.prep_cmds.clear();
  config::sunshine.prep_cmds.emplace_back("global-connect", "", false, config::prep_cmd_t::type_e::connect);

  const auto apps_file = root / "apps.json";
  write_text(apps_file, R"({"env":{},"apps":[{"name":"Default"}]})");
  auto proc = proc::parse(apps_file.string());
  config::sunshine.prep_cmds = saved_prep_cmds;
  ASSERT_TRUE(proc);

  const auto &app = proc->get_apps().at(0);
  ASSERT_EQ(app.prep_cmds.size(), 1);
  EXPECT_EQ(app.prep_cmds[0].do_cmd, plugins::script_command(dir / "do.ps1"));

  ASSERT_EQ(app.connect_cmds.size(), 2);
  EXPECT_EQ(app.connect_cmds[0].do_cmd, plugins::script_command(dir / "resume.ps1"));
  EXPECT_EQ(app.connect_cmds[0].env.at("SUNSHINE_PLUGIN_ID"), "p");
  EXPECT_EQ(app.connect_cmds[1].do_cmd, "global-connect");
}

TEST(PrepCmdEnvTest, AddsCommandVariables) {
  boost::process::v1::environment base;
  base["SHARED"] = "1";
  base["OVERRIDDEN"] = "base";

  proc::cmd_t cmd {"do", "undo", false};
  cmd.env = {{"OVERRIDDEN", "cmd"}, {"ADDED", "2"}};

  const auto env = proc::prep_cmd_env(base, cmd);
  EXPECT_EQ(env.at("SHARED").to_string(), "1");
  EXPECT_EQ(env.at("OVERRIDDEN").to_string(), "cmd");
  EXPECT_EQ(env.at("ADDED").to_string(), "2");
  EXPECT_EQ(base.at("OVERRIDDEN").to_string(), "base");
  EXPECT_EQ(base.count("ADDED"), 0);
}

namespace {
  /**
   * @brief A manifest with two actions and a panel that reads from a local port.
   *
   * @param id Plugin ID.
   * @param port Port the panel may read from, or 0 for none.
   * @return Manifest JSON.
   */
  json manifest_with_panel(const std::string &id, int port) {
    auto manifest = full_manifest(id);
    manifest["actions"] = json::array({
      {{"id", "test_start"}, {"label", "Start test"}, {"description", "Starts the service"}, {"script", "test-start.ps1"}},
      {{"id", "test_stop"}, {"script", "test-stop.ps1"}},
    });
    manifest["panel"] = {{"file", "panel.html"}};
    if (port != 0) {
      manifest["panel"]["port"] = port;
    }
    return manifest;
  }

  /**
   * @brief Write a plugin with actions and a panel, including the files its manifest references.
   *
   * @param parent Bundled or custom root.
   * @param id Plugin ID, also its directory name.
   * @param port Port the panel may read from, or 0 for none.
   * @return Plugin directory.
   */
  fs::path write_panel_plugin(const fs::path &parent, const std::string &id, int port) {
    const auto manifest = manifest_with_panel(id, port);
    const auto dir = parent / id;
    write_text(dir / "plugin.json", manifest.dump(2));
    for (const auto &[_, script] : manifest["scripts"].items()) {
      write_text(dir / script.get<std::string>(), "exit 0\n");
    }
    write_text(dir / "test-start.ps1", "exit 0\n");
    write_text(dir / "test-stop.ps1", "exit 0\n");
    write_text(dir / "panel.html", "<!doctype html><title>panel</title>");
    return dir;
  }
}  // namespace

TEST_F(PluginsTest, ParseManifestReadsActionsAndPanel) {
  const auto dir = write_panel_plugin(builtin_dir, "p", 8008);
  std::string error;
  const auto manifest = plugins::parse_manifest(manifest_with_panel("p", 8008), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  ASSERT_EQ(manifest->actions.size(), 2);
  EXPECT_EQ(manifest->actions[0].id, "test_start");
  EXPECT_EQ(manifest->actions[0].label, "Start test");
  EXPECT_EQ(manifest->actions[0].description, "Starts the service");
  EXPECT_EQ(manifest->actions[0].script, "test-start.ps1");
  EXPECT_EQ(manifest->actions[1].label, "test_stop");  // the id when no label is given
  ASSERT_TRUE(manifest->panel);
  EXPECT_EQ(manifest->panel->file, "panel.html");
  EXPECT_EQ(manifest->panel->port, 8008);
  EXPECT_EQ(manifest->panel->height, 360);
  EXPECT_FALSE(manifest->panel->fit);
  EXPECT_TRUE(manifest->panel->config_page);
}

TEST_F(PluginsTest, APanelCanStayOffTheConfigPage) {
  const auto dir = write_panel_plugin(builtin_dir, "p", 8008);
  auto node = manifest_with_panel("p", 8008);
  node["panel"]["config_page"] = false;
  std::string error;
  const auto manifest = plugins::parse_manifest(node, dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_FALSE(manifest->panel->config_page);
}

TEST_F(PluginsTest, APanelCanFitItsContent) {
  const auto dir = write_panel_plugin(builtin_dir, "p", 8008);
  auto node = manifest_with_panel("p", 8008);
  node["panel"]["height"] = "auto";
  std::string error;
  const auto manifest = plugins::parse_manifest(node, dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_TRUE(manifest->panel->fit);
  EXPECT_EQ(manifest->panel->height, 360);  // until its content is measured
}

TEST_F(PluginsTest, InvalidActionsAndPanelsAreRejected) {
  write_text(builtin_dir / "exists.ps1", "exit 0\n");
  write_text(builtin_dir / "panel.html", "");
  write_text(builtin_dir / "readme.txt", "");
  const std::vector<std::pair<std::string, std::string>> cases {
    {R"({"id":"p","actions":{}})", "'actions' must be an array"},
    {R"({"id":"p","actions":[1]})", "each action must be an object"},
    {R"({"id":"p","actions":[{"id":"Bad","script":"exists.ps1"}]})", "invalid action id 'Bad'"},
    {R"({"id":"p","actions":[{"id":"a"}]})", "action 'a' needs a script"},
    {R"({"id":"p","actions":[{"id":"a","script":"missing.ps1"}]})", "does not exist"},
    {R"({"id":"p","actions":[{"id":"a","script":"../exists.ps1"}]})", "must be a .ps1 file"},
    {R"({"id":"p","actions":[{"id":"a","script":"exists.ps1"},{"id":"a","script":"exists.ps1"}]})", "duplicate action id 'a'"},
    {R"({"id":"p","panel":"panel.html"})", "'panel' must be an object"},
    {R"({"id":"p","panel":{}})", "must be an .html file"},
    {R"({"id":"p","panel":{"file":"readme.txt"}})", "must be an .html file"},
    {R"({"id":"p","panel":{"file":"../panel.html"}})", "must be an .html file"},
    {R"({"id":"p","panel":{"file":"missing.html"}})", "does not exist"},
    {R"({"id":"p","panel":{"file":"panel.html","port":0}})", "'port' must be an integer from 1 to 65535"},
    {R"({"id":"p","panel":{"file":"panel.html","port":"8008"}})", "'port' must be an integer from 1 to 65535"},
    {R"({"id":"p","panel":{"file":"panel.html","height":50}})", "'height' must be \"auto\" or an integer from 100 to 2000"},
    {R"({"id":"p","panel":{"file":"panel.html","height":"tall"}})", "'height' must be \"auto\" or an integer"},
    {R"({"id":"p","panel":{"file":"panel.html","config_page":1}})", "panel 'config_page' must be a boolean"},
  };
  for (const auto &[manifest, expected] : cases) {
    std::string error;
    EXPECT_FALSE(plugins::parse_manifest(json::parse(manifest), builtin_dir, true, error)) << manifest;
    EXPECT_TRUE(error.contains(expected)) << manifest << ": " << error;
  }
}

TEST_F(PluginsTest, ListDescribesActionsAndPanel) {
  write_panel_plugin(builtin_dir, "p", 8008);
  write_plugin(builtin_dir, "plain", full_manifest("plain", 200));
  plugins::load(paths());

  const auto list = plugins::list();
  const auto plugin = find_plugin(list, "p");
  ASSERT_EQ(plugin["actions"].size(), 2);
  EXPECT_EQ(plugin["actions"][0], json({{"id", "test_start"}, {"label", "Start test"}, {"description", "Starts the service"}}));
  EXPECT_EQ(plugin["panel"], json({{"height", 360}, {"fit", false}, {"proxy", true}, {"config_page", true}}));

  const auto plain = find_plugin(list, "plain");
  EXPECT_TRUE(plain["actions"].empty());
  EXPECT_EQ(plain["summary"], "Tests things");
  EXPECT_EQ(plain["notice"], "Set it up first");
  EXPECT_EQ(plain["notice_url"], "https://example.invalid/setup");
  EXPECT_TRUE(plain["panel"].is_null());
}

TEST_F(PluginsTest, RunActionRunsItsScriptElevatedAndKeepsState) {
  const auto dir = write_panel_plugin(builtin_dir, "p", 0);
  plugins::load(paths());
  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error, true), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  ASSERT_EQ(plugins::start_task("p", plugins::action_e::run, error, false, "test_start"), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  ASSERT_EQ(calls.size(), 2);
  EXPECT_EQ(calls[1].command, plugins::script_command(dir / "test-start.ps1"));
  EXPECT_TRUE(calls[1].elevated);
  EXPECT_EQ(calls[1].working_dir, data_dir / "p");
  EXPECT_EQ(calls[1].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "2");

  const auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["active"], true);
  EXPECT_EQ(plugin["task"], json({{"action", "run"}, {"status", "succeeded"}, {"exit_code", 0}, {"action_id", "test_start"}}));
  const auto log = plugins::read_log("p");
  ASSERT_TRUE(log);
  EXPECT_TRUE(log->contains("Plugin p: Start test")) << *log;

  runner_exit_code = 3;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::run, error, false, "test_stop"), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  const auto failed = find_plugin(plugins::list(), "p");
  EXPECT_EQ(failed["task"]["status"], "failed");
  EXPECT_EQ(failed["task"]["exit_code"], 3);
  EXPECT_EQ(failed["installed"], true);  // a failed action changes nothing
  EXPECT_EQ(failed["active"], true);
}

TEST_F(PluginsTest, RunActionRequiresAnInstalledPluginAndAKnownAction) {
  write_panel_plugin(builtin_dir, "p", 0);
  plugins::load(paths());
  std::string error;
  EXPECT_EQ(plugins::start_task("p", plugins::action_e::run, error, false, "test_start"), plugins::result_e::not_installed);
  EXPECT_TRUE(error.contains("must be installed")) << error;
  EXPECT_EQ(plugins::start_task("p", plugins::action_e::run, error, false, "nope"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no action 'nope'")) << error;
  EXPECT_EQ(plugins::start_task("missing", plugins::action_e::run, error, false, "test_start"), plugins::result_e::not_found);
  EXPECT_TRUE(calls.empty());
}

TEST(PluginsProxyTest, AcceptsOnlyLocalAbsolutePaths) {
  EXPECT_TRUE(plugins::is_valid_proxy_path("/_input"));
  EXPECT_TRUE(plugins::is_valid_proxy_path("/_status?controller=c1&x=%20y"));
  EXPECT_FALSE(plugins::is_valid_proxy_path(""));
  EXPECT_FALSE(plugins::is_valid_proxy_path("_input"));
  EXPECT_FALSE(plugins::is_valid_proxy_path("http://evil.invalid/"));
  EXPECT_FALSE(plugins::is_valid_proxy_path("//evil.invalid/"));
  EXPECT_FALSE(plugins::is_valid_proxy_path("/a b"));
  EXPECT_FALSE(plugins::is_valid_proxy_path("/a\r\nHost: x"));
  EXPECT_FALSE(plugins::is_valid_proxy_path("/a\\b"));
  EXPECT_FALSE(plugins::is_valid_proxy_path("/a#b"));
  EXPECT_FALSE(plugins::is_valid_proxy_path("/" + std::string(512, 'a')));
}

TEST_F(PluginsTest, PanelFileFindsThePanel) {
  const auto dir = write_panel_plugin(builtin_dir, "p", 0);
  write_plugin(builtin_dir, "plain", full_manifest("plain", 200));
  plugins::load(paths());
  EXPECT_EQ(plugins::panel_file("p"), dir / "panel.html");
  EXPECT_FALSE(plugins::panel_file("plain"));
  EXPECT_FALSE(plugins::panel_file("missing"));
}

TEST_F(PluginsTest, ProxyGetForwardsToTheDeclaredPort) {
  boost::asio::io_context io;
  boost::asio::ip::tcp::acceptor acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}};
  const auto port = acceptor.local_endpoint().port();
  std::promise<std::string> request_line;
  std::jthread server([&acceptor, &request_line]() {
    boost::asio::ip::tcp::socket socket {acceptor.get_executor()};
    acceptor.accept(socket);
    boost::asio::streambuf buffer;
    boost::asio::read_until(socket, buffer, "\r\n\r\n");
    std::istream in(&buffer);
    std::string line;
    std::getline(in, line);
    request_line.set_value(line);
    const std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 11\r\nConnection: close\r\n\r\n{\"ok\":true}";
    boost::asio::write(socket, boost::asio::buffer(reply));
  });

  write_panel_plugin(builtin_dir, "p", port);
  plugins::load(paths());
  plugins::proxy_response_t response;
  std::string error;
  ASSERT_EQ(plugins::proxy_get("p", "/_input?x=1", response, error), plugins::result_e::ok) << error;
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(response.body, R"({"ok":true})");
  EXPECT_TRUE(request_line.get_future().get().starts_with("GET /_input?x=1 HTTP/1.1"));
}

TEST_F(PluginsTest, ProxyGetRejectsBadRequestsAndReportsAMissingService) {
  // A port nothing listens on: bind one, then close it.
  int closed_port = 0;
  {
    boost::asio::io_context io;
    boost::asio::ip::tcp::acceptor acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    closed_port = acceptor.local_endpoint().port();
  }
  write_panel_plugin(builtin_dir, "p", closed_port);
  write_panel_plugin(custom_dir, "noport", 0);
  plugins::load(paths());

  plugins::proxy_response_t response;
  std::string error;
  EXPECT_EQ(plugins::proxy_get("missing", "/_input", response, error), plugins::result_e::not_found);
  EXPECT_EQ(plugins::proxy_get("noport", "/_input", response, error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no panel port")) << error;
  EXPECT_EQ(plugins::proxy_get("p", "http://evil.invalid/", response, error), plugins::result_e::invalid);
  EXPECT_EQ(error, "invalid proxy path");
  EXPECT_EQ(plugins::proxy_get("p", "/_input", response, error), plugins::result_e::unavailable);
  EXPECT_TRUE(error.contains(std::format("nothing answered on local port {}", closed_port))) << error;
}

namespace {
  /**
   * @brief A local HTTP service that answers each request it accepts with the next reply, until they run out.
   */
  class reply_server_t {
  public:
    /**
     * @brief Start answering on an ephemeral loopback port.
     *
     * @param replies Raw HTTP responses, one per request; an empty one is a request left unanswered.
     */
    explicit reply_server_t(std::vector<std::string> replies):
        acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}},
        port {acceptor.local_endpoint().port()},
        server {[this, replies = std::move(replies)](std::stop_token stop) {
          for (const auto &reply : replies) {
            boost::asio::ip::tcp::socket socket {acceptor.get_executor()};
            acceptor.accept(socket);
            boost::asio::streambuf buffer;
            const auto head_size = boost::asio::read_until(socket, buffer, "\r\n\r\n");
            std::string request {boost::asio::buffers_begin(buffer.data()), boost::asio::buffers_end(buffer.data())};
            if (std::smatch length; std::regex_search(request, length, std::regex {"Content-Length: *([0-9]+)", std::regex::icase})) {
              const auto wanted = head_size + std::stoul(length[1].str());
              if (request.size() < wanted) {
                std::string rest(wanted - request.size(), '\0');
                boost::asio::read(socket, boost::asio::buffer(rest));
                request += rest;
              }
            }
            {
              std::scoped_lock lock {mutex};
              requests.push_back(std::move(request));
            }
            if (reply.empty()) {
              while (!stop.stop_requested() && !closed) {
                std::this_thread::sleep_for(10ms);
              }
              continue;
            }
            boost::asio::write(socket, boost::asio::buffer(reply));
          }
        }} {
    }

    /**
     * @brief Let a request left unanswered go.
     */
    void close() {
      closed = true;
    }

    /**
     * @brief The requests received so far, each with its headers and body.
     *
     * @return One raw request each.
     */
    std::vector<std::string> received() {
      std::scoped_lock lock {mutex};
      return requests;
    }

    boost::asio::io_context io;  ///< Context of the acceptor.
    boost::asio::ip::tcp::acceptor acceptor;  ///< Listening socket.
    int port;  ///< Port the service listens on.
    std::atomic_bool closed = false;  ///< Set to stop waiting on an unanswered request.
    std::mutex mutex;  ///< Guards `requests`.
    std::vector<std::string> requests;  ///< Requests received, raw.
    std::jthread server;  ///< Answers the requests.
  };

  /**
   * @brief An HTTP 200 response carrying a JSON body.
   *
   * @param body JSON text.
   * @return The raw response.
   */
  std::string json_reply(const std::string &body) {
    return std::format("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}", body.size(), body);
  }
}  // namespace

TEST_F(PluginsTest, PortStatusShowsWhatThePluginsServiceAnswers) {
  reply_server_t service {{
    json_reply(R"({"label": "Battery 80%", "icon": "material:battery_5_bar", "controllers": {"c0": 80}})"),
    json_reply(R"({"hidden": true})"),
    json_reply(R"({"label": 5, "icon": null, "hidden": "yes"})"),
  }};
  write_panel_plugin(builtin_dir, "p", service.port);
  plugins::load(paths());

  auto display = plugins::port_status({"p", "/_battery"});
  EXPECT_FALSE(display.hidden);
  EXPECT_EQ(display.label, "Battery 80%");
  EXPECT_EQ(display.icon, "material:battery_5_bar");

  display = plugins::port_status({"p", "/_battery"});
  EXPECT_TRUE(display.hidden);
  EXPECT_TRUE(display.label.empty());

  // Fields of the wrong type are ignored
  display = plugins::port_status({"p", "/_battery"});
  EXPECT_FALSE(display.hidden);
  EXPECT_TRUE(display.label.empty());
  EXPECT_TRUE(display.icon.empty());
}

TEST_F(PluginsTest, PortStatusChangesNothingWhenTheServiceCantBeRead) {
  reply_server_t service {{
    "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    json_reply("[1, 2]"),
    json_reply("not json"),
    "",  // never answers
  }};
  write_panel_plugin(builtin_dir, "p", service.port);
  plugins::load(paths());

  const auto unchanged = [](const client_commands::action_display_t &display) {
    return !display.hidden && display.label.empty() && display.icon.empty();
  };
  EXPECT_TRUE(unchanged(plugins::port_status({"p"})));
  EXPECT_TRUE(unchanged(plugins::port_status({"p", "/_battery", "extra"})));
  EXPECT_TRUE(unchanged(plugins::port_status({"missing", "/_battery"})));
  EXPECT_TRUE(unchanged(plugins::port_status({"p", "/_battery"})));  // 404
  EXPECT_TRUE(unchanged(plugins::port_status({"p", "/_battery"})));  // not an object
  EXPECT_TRUE(unchanged(plugins::port_status({"p", "/_battery"})));  // not JSON

  const auto started = std::chrono::steady_clock::now();
  EXPECT_TRUE(unchanged(plugins::port_status({"p", "/_battery"})));  // no answer: the menu doesn't wait long
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(plugins::PORT_STATUS_TIMEOUT_MS + 1500));
  service.close();
}

TEST_F(PluginsTest, PortStatusCommandsShowTheServicesLabelInClientMenus) {
  reply_server_t service {{
    json_reply(R"({"label": "Battery 45%", "icon": "material:battery_3_bar"})"),
    json_reply(R"({"hidden": true})"),
  }};
  const auto dir = write_panel_plugin(builtin_dir, "p", service.port);
  auto manifest = manifest_with_panel("p", service.port);
  manifest["client_commands"] = json::parse(std::format(R"([{{"id": "battery", "label": "Battery", "icon": "material:battery_unknown",
                                                           "action": "{}", "args": ["p", "/_battery"], "close_menu": false}}])",
                                                        plugins::PORT_STATUS_ACTION));
  write_text(dir / "plugin.json", manifest.dump(2));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());
  ASSERT_TRUE(client_commands::has_action(std::string {plugins::PORT_STATUS_ACTION}));

  const client_commands::run_context_t context;
  auto commands = plugins::offered_client_commands({}).at(0).grouped;
  ASSERT_EQ(commands.size(), 1);
  client_commands::apply_action_status(commands, context);
  ASSERT_EQ(commands.size(), 1);
  EXPECT_EQ(commands[0].label, "Battery 45%");
  EXPECT_EQ(commands[0].icon, "material:battery_3_bar");
  EXPECT_FALSE(commands[0].close_menu);

  commands = plugins::offered_client_commands({}).at(0).grouped;
  client_commands::apply_action_status(commands, context);
  EXPECT_TRUE(commands.empty());  // no controller connected
}

TEST_F(PluginsTest, MenuOfferedAsksThePluginsService) {
  reply_server_t service {{
    json_reply(R"({"controllers": {"c0": 80}, "label": "Battery 80%"})"),
    json_reply(R"({"hidden": false})"),
    json_reply(R"({"hidden": "yes"})"),
    json_reply(R"({"hidden": true})"),
    "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    json_reply("[1, 2]"),
    json_reply("not json"),
  }};
  write_panel_plugin(builtin_dir, "p", service.port);
  plugins::load(paths());

  EXPECT_TRUE(plugins::menu_offered("p", "/_battery"));
  EXPECT_TRUE(plugins::menu_offered("p", "/_battery"));
  EXPECT_TRUE(plugins::menu_offered("p", "/_battery"));  // a hidden that isn't a boolean is ignored
  EXPECT_FALSE(plugins::menu_offered("p", "/_battery"));
  // No usable answer: the service can't run the commands either
  EXPECT_FALSE(plugins::menu_offered("p", "/_battery"));  // 404
  EXPECT_FALSE(plugins::menu_offered("p", "/_battery"));  // not an object
  EXPECT_FALSE(plugins::menu_offered("p", "/_battery"));  // not JSON
  EXPECT_FALSE(plugins::menu_offered("missing", "/_battery"));
  const auto requests = service.received();
  ASSERT_EQ(requests.size(), 7);
  EXPECT_TRUE(requests[0].starts_with("GET /_battery HTTP/1.1")) << requests[0];
}

TEST_F(PluginsTest, AMenuStatusOffersThePluginsCommandsOnlyWhileItsServiceSaysSo) {
  reply_server_t service {{
    json_reply(R"({"label": "Battery 80%"})"),
    json_reply(R"({"hidden": true})"),
  }};
  const auto dir = write_panel_plugin(builtin_dir, "p", service.port);
  auto manifest = manifest_with_panel("p", service.port);
  manifest["menu_status"] = "/_battery";
  manifest["client_commands"] = json::parse(R"([{"id": "top", "top_level": true, "steps": [[27]]}, {"id": "esc", "steps": [[27]]}])");
  write_text(dir / "plugin.json", manifest.dump(2));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());
  EXPECT_EQ(plugins::offered_client_commands({}).at(0).menu_status, "/_battery");
  client_commands::set_file_for_testing(root / "client_commands.json");

  // A controller is connected: the plugin's group and its top-level command are offered
  auto offer = client_commands::current_offer();
  ASSERT_EQ(offer.groups.size(), 1);
  EXPECT_EQ(offer.groups[0].commands.size(), 1);
  EXPECT_TRUE(client_commands::find(offer, "plugin:p/top"));

  // None is: nothing of the plugin's is
  offer = client_commands::current_offer();
  EXPECT_TRUE(offer.groups.empty());
  EXPECT_FALSE(client_commands::find(offer, "plugin:p/top"));
  EXPECT_EQ(service.received().size(), 2);
}

TEST_F(PluginsTest, PortPostSendsTheBodyAndReportsWhatTheServiceRefuses) {
  reply_server_t service {{
    json_reply(R"({"volume": 0.8})"),
    "HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\nContent-Length: 26\r\nConnection: close\r\n\r\n{\"error\": \"no such level\"}",
    "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
  }};
  write_panel_plugin(builtin_dir, "p", service.port);
  plugins::load(paths());

  auto result = plugins::port_post({"p", "/_audio", R"({"do": "level", "step": 0.1})"});
  EXPECT_TRUE(result.ok) << result.message;
  const auto requests = service.received();
  ASSERT_EQ(requests.size(), 1);
  EXPECT_TRUE(requests[0].starts_with("POST /_audio HTTP/1.1")) << requests[0];
  EXPECT_TRUE(requests[0].contains("Content-Type: application/json")) << requests[0];
  EXPECT_TRUE(requests[0].ends_with(R"({"do": "level", "step": 0.1})")) << requests[0];

  result = plugins::port_post({"p", "/_audio", "{}"});
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.message, "no such level");
  result = plugins::port_post({"p", "/_audio", "{}"});
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.message, "HTTP 500");

  result = plugins::port_post({"p", "/_audio"});
  EXPECT_FALSE(result.ok);
  EXPECT_TRUE(result.message.contains("needs a plugin ID, a path and a body")) << result.message;
  result = plugins::port_post({"missing", "/_audio", "{}"});
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.message, "The plugin's service isn't running");
}

TEST_F(PluginsTest, PortPostCommandsStepAndShowTheStateTheyChange) {
  reply_server_t service {{
    json_reply(R"({"label": "Volume 70% → 80%", "icon": "material:volume_up"})"),
    json_reply(R"({"volume": 0.8})"),
  }};
  const auto dir = write_panel_plugin(builtin_dir, "p", service.port);
  auto manifest = manifest_with_panel("p", service.port);
  const std::vector<std::string> up_args {"p", "/_audio", R"({"do":"level","step":0.1})", "/_volume?dir=up"};
  manifest["client_commands"] = json::array({
    {{"id", "up"}, {"label", "Volume up"}, {"action", plugins::PORT_POST_ACTION}, {"args", up_args}, {"close_menu", false}},
    {{"id", "plain"}, {"label", "Plain"}, {"action", plugins::PORT_POST_ACTION}, {"args", {"p", "/_audio", "{}"}}},
  });
  write_text(dir / "plugin.json", manifest.dump(2));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());
  ASSERT_TRUE(client_commands::has_action(std::string {plugins::PORT_POST_ACTION}));

  // Only the command with a status path asks the service how to show it
  auto commands = plugins::offered_client_commands({}).at(0).grouped;
  client_commands::apply_action_status(commands, client_commands::run_context_t {});
  ASSERT_EQ(commands.size(), 2);
  EXPECT_EQ(commands[0].label, "Volume 70% → 80%");
  EXPECT_EQ(commands[0].icon, "material:volume_up");
  EXPECT_EQ(commands[1].label, "Plain");
  ASSERT_EQ(service.received().size(), 1);
  EXPECT_TRUE(service.received()[0].starts_with("GET /_volume?dir=up HTTP/1.1"));

  EXPECT_TRUE(plugins::port_post(up_args).ok);
  EXPECT_TRUE(service.received().at(1).ends_with(R"({"do":"level","step":0.1})"));
}

namespace {
  /**
   * @brief A local HTTP service that accepts one connection and lets the test script what it sends.
   */
  class one_shot_service_t {
  public:
    /**
     * @brief Listen on an ephemeral loopback port and serve one connection with `serve`.
     *
     * @param serve Called with the connected socket once the request head has been read.
     */
    explicit one_shot_service_t(std::function<void(boost::asio::ip::tcp::socket &)> serve):
        acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}},
        thread {[this, serve = std::move(serve)]() {
          boost::asio::ip::tcp::socket socket {acceptor.get_executor()};
          boost::system::error_code ec;
          acceptor.accept(socket, ec);
          if (ec) {
            return;
          }
          boost::asio::streambuf buffer;
          boost::asio::read_until(socket, buffer, "\r\n\r\n", ec);
          if (!ec) {
            serve(socket);
          }
        }} {
    }

    /**
     * @brief The port the service listens on.
     *
     * @return Port number.
     */
    int port() const {
      return acceptor.local_endpoint().port();
    }

  private:
    boost::asio::io_context io;  ///< I/O context of the acceptor.
    boost::asio::ip::tcp::acceptor acceptor;  ///< Listening socket.
    std::jthread thread;  ///< Serves the one connection.
  };

  /**
   * @brief Head of a server-sent event stream that ends when the connection closes.
   */
  constexpr auto event_stream_head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";

  /**
   * @brief A head callback that ignores the head.
   */
  const plugins::proxy_head_t ignore_head = [](int, const std::string &) {
  };
}  // namespace

TEST_F(PluginsTest, ProxyStreamPassesEachPieceOnAsItArrives) {
  std::promise<void> first_seen;
  auto first_seen_future = first_seen.get_future();
  one_shot_service_t service([&first_seen_future](boost::asio::ip::tcp::socket &socket) {
    boost::asio::write(socket, boost::asio::buffer(std::string(event_stream_head) + "data: 1\n\n"));
    // A proxy that collected the body would never pass "data: 1" on, and this would time out.
    if (first_seen_future.wait_for(5s) == std::future_status::ready) {
      boost::asio::write(socket, boost::asio::buffer(std::string("data: 2\n\n")));
    }
  });
  write_panel_plugin(builtin_dir, "p", service.port());
  plugins::load(paths());

  int status = 0;
  std::string content_type;
  std::string received;
  bool signalled = false;
  const plugins::proxy_head_t on_head = [&](int s, const std::string &type) {
    status = s;
    content_type = type;
  };
  const plugins::proxy_data_t on_data = [&](std::string_view data) {
    received.append(data);
    if (!signalled && received.contains("data: 1")) {
      signalled = true;
      first_seen.set_value();
    }
    return true;
  };
  std::string error;
  ASSERT_EQ(plugins::proxy_stream("p", "/_events", on_head, on_data, 10s, error), plugins::result_e::ok) << error;
  EXPECT_EQ(status, 200);
  EXPECT_EQ(content_type, "text/event-stream");
  EXPECT_EQ(received, "data: 1\n\ndata: 2\n\n");
}

TEST_F(PluginsTest, ProxyStreamEndsAtItsDeadline) {
  std::promise<void> release;
  auto released = release.get_future();
  one_shot_service_t service([&released](boost::asio::ip::tcp::socket &socket) {
    boost::asio::write(socket, boost::asio::buffer(std::string(event_stream_head) + "data: 1\n\n"));
    released.wait_for(10s);  // keeps the stream open
  });
  write_panel_plugin(builtin_dir, "p", service.port());
  plugins::load(paths());

  const plugins::proxy_data_t keep_reading = [](std::string_view) {
    return true;
  };
  std::string error;
  const auto started = std::chrono::steady_clock::now();
  const auto result = plugins::proxy_stream("p", "/_events", ignore_head, keep_reading, 1500ms, error);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  release.set_value();
  EXPECT_EQ(result, plugins::result_e::ok) << error;
  EXPECT_GE(elapsed, 1500ms);
  EXPECT_LT(elapsed, 5s);
}

TEST_F(PluginsTest, ProxyStreamStopsWhenTheReaderDoes) {
  std::promise<void> release;
  auto released = release.get_future();
  one_shot_service_t service([&released](boost::asio::ip::tcp::socket &socket) {
    boost::asio::write(socket, boost::asio::buffer(std::string(event_stream_head) + "data: 1\n\n"));
    released.wait_for(10s);
  });
  write_panel_plugin(builtin_dir, "p", service.port());
  plugins::load(paths());

  int pieces = 0;
  const plugins::proxy_data_t stop_reading = [&pieces](std::string_view) {
    ++pieces;
    return false;
  };
  std::string error;
  const auto started = std::chrono::steady_clock::now();
  const auto result = plugins::proxy_stream("p", "/_events", ignore_head, stop_reading, 10s, error);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  release.set_value();
  EXPECT_EQ(result, plugins::result_e::ok) << error;
  EXPECT_EQ(pieces, 1);
  EXPECT_LT(elapsed, 3s);
}

TEST_F(PluginsTest, ProxyStreamEndsAtShutdownUntilTheNextLoad) {
  std::promise<void> release;
  auto released = release.get_future().share();
  one_shot_service_t service([released](boost::asio::ip::tcp::socket &socket) {
    boost::asio::write(socket, boost::asio::buffer(std::string(event_stream_head) + "data: 1\n\n"));
    released.wait_for(10s);
  });
  write_panel_plugin(builtin_dir, "p", service.port());
  plugins::load(paths());

  std::promise<void> streaming;
  bool signalled = false;
  const plugins::proxy_data_t on_data = [&](std::string_view) {
    if (!signalled) {
      signalled = true;
      streaming.set_value();
    }
    return true;
  };
  std::string error;
  auto running = std::async(std::launch::async, [&]() {
    return plugins::proxy_stream("p", "/_events", ignore_head, on_data, 10s, error);
  });
  ASSERT_EQ(streaming.get_future().wait_for(5s), std::future_status::ready);
  const auto stopped_at = std::chrono::steady_clock::now();
  plugins::stop_proxy_streams();
  ASSERT_EQ(running.wait_for(5s), std::future_status::ready);
  EXPECT_LT(std::chrono::steady_clock::now() - stopped_at, 3s);
  EXPECT_EQ(running.get(), plugins::result_e::ok) << error;
  release.set_value();

  // Loading the registry again (as Sunshine does on start) lets streams run again: this one waits on the
  // service's listening socket until its deadline instead of being aborted at once.
  plugins::load(paths());
  const auto restarted_at = std::chrono::steady_clock::now();
  plugins::proxy_stream("p", "/_events", ignore_head, on_data, 1s, error);
  EXPECT_GE(std::chrono::steady_clock::now() - restarted_at, 900ms) << error;
}

TEST_F(PluginsTest, ProxyStreamReportsAResponseWithoutABody) {
  one_shot_service_t service([](boost::asio::ip::tcp::socket &socket) {
    boost::asio::write(socket, boost::asio::buffer(std::string("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")));
  });
  write_panel_plugin(builtin_dir, "p", service.port());
  plugins::load(paths());

  int status = 0;
  int pieces = 0;
  const plugins::proxy_head_t on_head = [&status](int s, const std::string &) {
    status = s;
  };
  const plugins::proxy_data_t on_data = [&pieces](std::string_view) {
    ++pieces;
    return true;
  };
  std::string error;
  EXPECT_EQ(plugins::proxy_stream("p", "/_events", on_head, on_data, 5s, error), plugins::result_e::ok) << error;
  EXPECT_EQ(status, 404);
  EXPECT_EQ(pieces, 0);
}

TEST_F(PluginsTest, ProxyStreamRejectsBadRequestsAndReportsAMissingService) {
  int closed_port = 0;
  {
    boost::asio::io_context io;
    boost::asio::ip::tcp::acceptor acceptor {io, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    closed_port = acceptor.local_endpoint().port();
  }
  write_panel_plugin(builtin_dir, "p", closed_port);
  write_panel_plugin(custom_dir, "noport", 0);
  plugins::load(paths());

  bool head_called = false;
  const plugins::proxy_head_t on_head = [&head_called](int, const std::string &) {
    head_called = true;
  };
  const plugins::proxy_data_t on_data = [](std::string_view) {
    return true;
  };
  std::string error;
  EXPECT_EQ(plugins::proxy_stream("missing", "/_events", on_head, on_data, 1s, error), plugins::result_e::not_found);
  EXPECT_EQ(plugins::proxy_stream("noport", "/_events", on_head, on_data, 1s, error), plugins::result_e::invalid);
  EXPECT_EQ(plugins::proxy_stream("p", "//evil.invalid/", on_head, on_data, 1s, error), plugins::result_e::invalid);
  EXPECT_EQ(plugins::proxy_stream("p", "/_events", on_head, on_data, 1s, error), plugins::result_e::unavailable);
  EXPECT_TRUE(error.contains(std::format("nothing answered on local port {}", closed_port))) << error;
  EXPECT_FALSE(head_called);
}

#ifdef _WIN32
/**
 * @brief Fixture that runs plugin scripts with the real PowerShell runner.
 */
class PluginsPowerShellTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    plugins::reset_script_runner_for_testing();
  }

  /**
   * @brief Create a plugin whose install script has the given body.
   *
   * @param body PowerShell code.
   */
  void write_install_plugin(const std::string &body) {
    const json manifest = {
      {"id", "ps"},
      {"name", "PowerShell"},
      {"scripts", {{"install", "install.ps1"}}},
      {"options", json::array({{{"id", "greeting"}, {"type", "string"}, {"default", "world"}}})},
    };
    write_text(builtin_dir / "ps" / "plugin.json", manifest.dump());
    write_text(builtin_dir / "ps" / "install.ps1", body);
    plugins::load(paths());
  }
};

TEST_F(PluginsPowerShellTest, RunsScriptAndCapturesOutput) {
  write_install_plugin("Write-Output \"hello $env:SUNSHINE_PLUGIN_OPT_GREETING from $((Get-Location).Path)\"\nexit 0\n");

  std::string error;
  ASSERT_EQ(plugins::start_task("ps", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();

  const auto plugin = find_plugin(plugins::list(), "ps");
  const auto log = plugins::read_log("ps").value_or("");
  EXPECT_EQ(plugin["task"]["status"], "succeeded") << log;
  EXPECT_TRUE(log.contains("hello world from")) << log;
}

TEST_F(PluginsPowerShellTest, ReportsScriptExitCode) {
  write_install_plugin("exit 7\n");

  std::string error;
  ASSERT_EQ(plugins::start_task("ps", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();

  const auto plugin = find_plugin(plugins::list(), "ps");
  EXPECT_EQ(plugin["task"]["status"], "failed");
  EXPECT_EQ(plugin["task"]["exit_code"], 7);
}

TEST_F(PluginsPowerShellTest, FailsWhenScriptCannotStart) {
  write_install_plugin("exit 0\n");
  // A file where the data directory belongs leaves the script without a valid working directory.
  write_text(data_dir / "ps", "");

  std::string error;
  ASSERT_EQ(plugins::start_task("ps", plugins::action_e::install, error), plugins::result_e::ok);
  plugins::wait_for_task();

  const auto plugin = find_plugin(plugins::list(), "ps");
  EXPECT_EQ(plugin["task"]["status"], "failed");
  EXPECT_EQ(plugin["task"]["exit_code"], -1);
}

TEST_F(PluginsPowerShellTest, CancelStopsRunningScript) {
  write_install_plugin("Start-Sleep -Seconds 60\n");

  std::string error;
  ASSERT_EQ(plugins::start_task("ps", plugins::action_e::install, error), plugins::result_e::ok);
  std::this_thread::sleep_for(500ms);

  const auto start = std::chrono::steady_clock::now();
  plugins::cancel_task();
  EXPECT_LT(std::chrono::steady_clock::now() - start, 10s);

  const auto plugin = find_plugin(plugins::list(), "ps");
  EXPECT_EQ(plugin["task"]["status"], "failed");
  EXPECT_EQ(plugin["task"]["exit_code"], -1);
}
#endif


TEST_F(PluginsTest, ParseManifestReadsClientCommands) {
  write_text(builtin_dir / "toggle.ps1", "exit 0\n");
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(R"({
    "id": "p", "elevated": true, "icon": "material:pause", "menu_label": "Pause", "mute_stream_file": "mute.json",
    "client_commands": [
      {"id": "toggle", "label": "Suspend", "icon": "material:pause_circle", "top_level": true, "script": "toggle.ps1", "args": ["on", "two words"]},
      {"id": "keys", "steps": [[17, 27]], "close_menu": false, "elevated": false}
    ]
  })"),
                                          builtin_dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->icon, "material:pause");
  EXPECT_EQ(manifest->menu_label, "Pause");
  EXPECT_EQ(manifest->mute_stream_file, "mute.json");
  ASSERT_EQ(manifest->client_commands.size(), 2);

  const auto &toggle = manifest->client_commands[0];
  EXPECT_EQ(toggle.label, "Suspend");
  EXPECT_EQ(toggle.icon, "material:pause_circle");
  EXPECT_TRUE(toggle.top_level);
  EXPECT_TRUE(toggle.close_menu);
  EXPECT_TRUE(toggle.elevated);
  EXPECT_EQ(toggle.script, "toggle.ps1");
  EXPECT_EQ(toggle.args, (std::vector<std::string> {"on", "two words"}));

  const auto &keys = manifest->client_commands[1];
  EXPECT_EQ(keys.label, "keys");
  EXPECT_FALSE(keys.top_level);
  EXPECT_FALSE(keys.close_menu);
  EXPECT_FALSE(keys.elevated);
  EXPECT_EQ(keys.steps, (std::vector<std::vector<std::uint16_t>> {{17, 27}}));
}

TEST_F(PluginsTest, InvalidClientCommandsAreRejected) {
  write_text(builtin_dir / "exists.ps1", "exit 0\n");
  const std::vector<std::pair<std::string, std::string>> cases {
    {R"({"id":"p","client_commands":{}})", "'client_commands' must be an array"},
    {R"({"id":"p","client_commands":[{"id":"a","steps":[[27]],"programs":"a.exe"}]})", "'programs' must be a non-empty array"},
    {R"({"id":"p","client_commands":[{"id":"a","steps":[[27]],"programs":[]}]})", "'programs' must be a non-empty array"},
    {R"({"id":"p","client_commands":[{"id":"a","steps":[[27]],"programs":[1]}]})", "'programs' must be a non-empty array"},
    {R"({"id":"p","client_commands":[{"id":"a","steps":[[27]],"programs":[""]}]})", "'programs' must be a non-empty array"},
    {R"({"id":"p","client_commands":[1]})", "each client command must be an object"},
    {R"({"id":"p","client_commands":[{"id":"Bad","script":"exists.ps1"}]})", "invalid client command id 'Bad'"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1"},{"id":"a","script":"exists.ps1"}]})", "duplicate client command id 'a'"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1","top_level":"yes"}]})", "'top_level' must be a boolean"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1","close_menu":1}]})", "'close_menu' must be a boolean"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1","elevated":"no"}]})", "'elevated' must be a boolean"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1","args":"x"}]})", "'args' must be an array of strings"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1","args":[1]}]})", "'args' must be an array of strings"},
    {R"({"id":"p","client_commands":[{"id":"a"}]})", "needs exactly one of a script, steps or an action"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1","steps":[[27]]}]})", "needs exactly one of a script, steps or an action"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"exists.ps1","action":"x.y"}]})", "needs exactly one of a script, steps or an action"},
    {R"({"id":"p","client_commands":[{"id":"a","steps":[[27]],"action":"x.y"}]})", "needs exactly one of a script, steps or an action"},
    {R"({"id":"p","client_commands":[{"id":"a","action":5}]})", "'action' must be a string"},
    {R"({"id":"p","client_commands":[{"id":"a","action":""}]})", "invalid action ''"},
    {R"({"id":"p","client_commands":[{"id":"a","action":"Bad.Name"}]})", "invalid action 'Bad.Name'"},
    {R"({"id":"p","client_commands":[{"id":"a","steps":[[0]]}]})", "key codes"},
    {R"({"id":"p","client_commands":[{"id":"a","script":"missing.ps1"}]})", "does not exist"},
    {R"({"id":"p","client_commands":[{"id":"a","label":5,"script":"exists.ps1"}]})", "'label' must be a string"},
    {R"({"id":"p","icon":5})", "'icon' must be a string"},
    {R"({"id":"p","menu_label":5})", "'menu_label' must be a string"},
    {R"({"id":"p","menu_status":5})", "'menu_status' must be a string"},
    {R"({"id":"p","menu_status":"/_battery"})", "'menu_status' must be a path starting with '/' on the plugin's panel port"},
    {R"({"id":"p","mute_stream_file":5})", "'mute_stream_file' must be a string"},
    {R"({"id":"p","mute_stream_file":"../mute.json"})", "'mute_stream_file' must be a file name"},
    {R"({"id":"p","mute_stream_file":"sub\\mute.json"})", "'mute_stream_file' must be a file name"},
    {R"({"id":"p","mute_stream_file":".mute.json"})", "'mute_stream_file' must be a file name"},
  };
  for (const auto &[manifest, expected] : cases) {
    std::string error;
    EXPECT_FALSE(plugins::parse_manifest(json::parse(manifest), builtin_dir, true, error)) << manifest;
    EXPECT_TRUE(error.contains(expected)) << manifest << ": " << error;
  }
}

TEST_F(PluginsTest, CommandsLimitedToProgramsFollowTheForegroundProgram) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"name", "P"},
                                   {"client_commands", json::parse(R"([
                                     {"id": "always", "steps": [[27]]},
                                     {"id": "paint", "steps": [[27]], "programs": ["C:\\Apps\\Photoshop.exe", "gimp.exe"]},
                                     {"id": "top", "top_level": true, "steps": [[27]], "programs": ["gimp.exe"]}
                                   ])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto ids = [](const std::vector<client_commands::command_t> &commands) {
    std::vector<std::string> out;
    for (const auto &command : commands) {
      out.push_back(command.id);
    }
    return out;
  };
  using ids_t = std::vector<std::string>;

  client_commands::set_foreground_program_for_testing("GIMP.EXE");
  auto offered = plugins::offered_client_commands({}).at(0);
  EXPECT_EQ(offered.name, "P");  // the group is named after the plugin without a menu_label
  EXPECT_EQ(ids(offered.grouped), (ids_t {"plugin:p/always", "plugin:p/paint"}));
  EXPECT_EQ(ids(offered.top_level), (ids_t {"plugin:p/top"}));

  // A path in the manifest matches by its file name
  client_commands::set_foreground_program_for_testing("photoshop.exe");
  offered = plugins::offered_client_commands({}).at(0);
  EXPECT_EQ(ids(offered.grouped), (ids_t {"plugin:p/always", "plugin:p/paint"}));
  EXPECT_TRUE(offered.top_level.empty());

  for (const auto *program : {"notepad.exe", ""}) {
    client_commands::set_foreground_program_for_testing(program);
    offered = plugins::offered_client_commands({}).at(0);
    EXPECT_EQ(ids(offered.grouped), (ids_t {"plugin:p/always"})) << program;
    EXPECT_TRUE(offered.top_level.empty()) << program;
  }

  const auto listed = find_plugin(plugins::list(), "p")["client_commands"];
  EXPECT_EQ(listed[0]["programs"], json::array());
  EXPECT_EQ(listed[2]["programs"], json::array({"gimp.exe"}));
}

TEST_F(PluginsTest, APluginsMenuLabelNamesItsGroup) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"name", "Stadia Controller"},
                                   {"menu_label", "Stadia"},
                                   {"icon", "material:stadia_controller"},
                                   {"client_commands", json::parse(R"([{"id": "audio", "steps": [[27]]}])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto offered = plugins::offered_client_commands({});
  ASSERT_EQ(offered.size(), 1);
  EXPECT_EQ(offered[0].name, "Stadia");
  EXPECT_EQ(offered[0].icon, "material:stadia_controller");
  EXPECT_EQ(find_plugin(plugins::list(), "p")["name"], "Stadia Controller");
}

TEST_F(PluginsTest, APluginCommandCanNeedAProgramToBeRunningRatherThanInFront) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"client_commands", json::parse(R"([{"id": "record", "steps": [[27]], "programs": ["~obs64.exe"]}])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());
  client_commands::set_foreground_program_for_testing("game.exe");

  client_commands::set_running_programs_for_testing(std::vector<std::string> {"game.exe", "OBS64.EXE"});
  ASSERT_EQ(plugins::offered_client_commands({}).size(), 1);
  EXPECT_EQ(plugins::offered_client_commands({}).at(0).grouped.at(0).id, "plugin:p/record");

  client_commands::set_running_programs_for_testing(std::vector<std::string> {"game.exe"});
  EXPECT_TRUE(plugins::offered_client_commands({}).empty() || plugins::offered_client_commands({}).at(0).grouped.empty());
}

TEST_F(PluginsTest, OverridesReplaceTheProgramsACommandIsLimitedTo) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"name", "P"},
                                   {"client_commands", json::parse(R"([
                                     {"id": "limited", "steps": [[27]], "programs": ["gimp.exe"]},
                                     {"id": "open", "steps": [[27]]}
                                   ])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto offered_ids = [](const client_commands::plugin_overrides_t &overrides) {
    std::vector<std::string> out;
    for (const auto &command : plugins::offered_client_commands({}, overrides).at(0).grouped) {
      out.push_back(command.id);
    }
    return out;
  };
  using ids_t = std::vector<std::string>;
  using programs_t = std::vector<std::string>;
  const ids_t both {"plugin:p/limited", "plugin:p/open"};
  const ids_t only_open {"plugin:p/open"};
  const ids_t none {};

  client_commands::plugin_override_t replaced;
  replaced.programs = programs_t {"game.exe"};
  client_commands::plugin_override_t any;
  any.programs = programs_t {};
  client_commands::plugin_override_t label_only;
  label_only.label = "Renamed";
  client_commands::plugin_override_t off;
  off.enabled = false;

  // An override that doesn't set programs keeps the plugin's
  client_commands::set_foreground_program_for_testing("notepad.exe");
  EXPECT_EQ(offered_ids({{"p/limited", label_only}}), only_open);

  // A list replaces the plugin's rather than adding to it
  EXPECT_EQ(offered_ids({{"p/limited", replaced}}), only_open);
  client_commands::set_foreground_program_for_testing("game.exe");
  EXPECT_EQ(offered_ids({{"p/limited", replaced}}), both);
  client_commands::set_foreground_program_for_testing("gimp.exe");
  EXPECT_EQ(offered_ids({{"p/limited", replaced}}), only_open);

  // An empty list removes the limit
  client_commands::set_foreground_program_for_testing("notepad.exe");
  EXPECT_EQ(offered_ids({{"p/limited", any}}), both);

  // A command that's turned off isn't offered, whatever else its override sets
  EXPECT_EQ(offered_ids({{"p/limited", any}, {"p/open", off}}), ids_t {"plugin:p/limited"});

  // A command the plugin didn't limit can be limited
  EXPECT_EQ(offered_ids({{"p/open", replaced}}), none);
  client_commands::set_foreground_program_for_testing("game.exe");
  EXPECT_EQ(offered_ids({{"p/open", replaced}}), only_open);
}

TEST_F(PluginsTest, ALimitedCommandOutOfScopeIsNotOfferedOrRunnable) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"name", "P"},
                                   {"client_commands", json::parse(R"([{"id": "paint", "steps": [[27]], "programs": ["gimp.exe"]}])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());
  client_commands::set_file_for_testing(root / "client_commands.json");

  client_commands::set_foreground_program_for_testing("gimp.exe");
  auto offer = client_commands::current_offer();
  ASSERT_EQ(offer.groups.size(), 1);
  EXPECT_EQ(offer.groups[0].kind, "plugin");
  EXPECT_TRUE(client_commands::find(offer, "plugin:p/paint"));

  // A plugin left with nothing to offer gets no empty page
  client_commands::set_foreground_program_for_testing("notepad.exe");
  offer = client_commands::current_offer();
  EXPECT_TRUE(offer.groups.empty());
  EXPECT_FALSE(client_commands::find(offer, "plugin:p/paint"));
}

TEST_F(PluginsTest, ActivePluginsOfferTheirClientCommands) {
  const auto dir = write_plugin(builtin_dir, "nyrna", {
                                                       {"id", "nyrna"},
                                                       {"name", "Nyrna"},
                                                       {"icon", "material:pause"},
                                                       {"elevated", true},
                                                       {"order", 10},
                                                       {"options", json::array({{{"id", "minimize"}, {"type", "boolean"}, {"default", true}}})},
                                                     });
  write_text(dir / "toggle.ps1", "exit 0\n");
  auto manifest = json::parse(read_text(dir / "plugin.json"));
  manifest["client_commands"] = json::parse(R"([
    {"id": "toggle", "label": "Nyrna Suspend", "top_level": true, "script": "toggle.ps1", "args": ["say \"hi\""]},
    {"id": "esc", "label": "Escape", "steps": [[27]]}
  ])");
  write_text(dir / "plugin.json", manifest.dump());
  write_plugin(builtin_dir, "inactive", {{"id", "inactive"}, {"client_commands", json::parse(R"([{"id": "esc", "steps": [[27]]}])")}});
  write_plugin(builtin_dir, "none", {{"id", "none"}});
  write_text(state_file, R"({"plugins":{
    "nyrna":{"installed":true,"active":true},
    "inactive":{"installed":true,"active":false},
    "none":{"installed":true,"active":true}
  }})");
  plugins::load(paths());

  const auto offered = plugins::offered_client_commands({});
  ASSERT_EQ(offered.size(), 1);
  EXPECT_EQ(offered[0].id, "nyrna");
  EXPECT_EQ(offered[0].name, "Nyrna");
  EXPECT_EQ(offered[0].icon, "material:pause");

  ASSERT_EQ(offered[0].top_level.size(), 1);
  const auto &toggle = offered[0].top_level[0];
  EXPECT_EQ(toggle.id, "plugin:nyrna/toggle");
  EXPECT_EQ(toggle.type, client_commands::type_e::script);
  EXPECT_EQ(toggle.cmd, plugins::script_command(dir / "toggle.ps1") + R"( "say \"hi\"")");
  EXPECT_EQ(fs::path(toggle.working_dir), dir);
  EXPECT_TRUE(toggle.elevated);
  EXPECT_EQ(toggle.env.at("SUNSHINE_PLUGIN_ID"), "nyrna");
  EXPECT_EQ(toggle.env.at("SUNSHINE_PLUGIN_OPT_MINIMIZE"), "true");
  EXPECT_EQ(toggle.log_file.filename(), "nyrna.log");

  ASSERT_EQ(offered[0].grouped.size(), 1);
  EXPECT_EQ(offered[0].grouped[0].id, "plugin:nyrna/esc");
  EXPECT_EQ(offered[0].grouped[0].type, client_commands::type_e::keys);
  EXPECT_TRUE(offered[0].grouped[0].env.empty());

  // An app that opts out of the plugin doesn't get them
  EXPECT_TRUE(plugins::offered_client_commands({"nyrna"}).empty());

  const auto listed = find_plugin(plugins::list(), "nyrna");
  EXPECT_EQ(listed["icon"], "material:pause");
  ASSERT_EQ(listed["client_commands"].size(), 2);
  EXPECT_EQ(listed["client_commands"][0]["top_level"], true);
  EXPECT_EQ(listed["client_commands"][0]["script"], "toggle.ps1");
  EXPECT_EQ(listed["client_commands"][1]["steps"], json::parse("[[27]]"));
}

TEST_F(PluginsTest, ActionCommandsAreOnlyForBundledPlugins) {
  const auto manifest = json::parse(R"({"id":"p","client_commands":[{"id":"pad","action":"test.switch","args":["dualsense"]}]})");

  std::string error;
  const auto bundled = plugins::parse_manifest(manifest, builtin_dir, true, error);
  ASSERT_TRUE(bundled) << error;
  ASSERT_EQ(bundled->client_commands.size(), 1);
  EXPECT_EQ(bundled->client_commands[0].action, "test.switch");
  EXPECT_EQ(bundled->client_commands[0].args, (std::vector<std::string> {"dualsense"}));
  EXPECT_TRUE(bundled->client_commands[0].script.empty());

  EXPECT_FALSE(plugins::parse_manifest(manifest, custom_dir, false, error));
  EXPECT_TRUE(error.contains("only plugins that come with Sunshine can run an action")) << error;
}

TEST_F(PluginsTest, ActionCommandsAreOfferedAsActions) {
  write_plugin(builtin_dir, "pad", {
                                     {"id", "pad"},
                                     {"name", "Pad"},
                                     {"client_commands", json::parse(R"([
                                       {"id": "xbox", "label": "Xbox", "action": "test.switch", "args": ["xbox"], "close_menu": false}
                                     ])")},
                                   });
  write_text(state_file, R"({"plugins":{"pad":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto offered = plugins::offered_client_commands({});
  ASSERT_EQ(offered.size(), 1);
  ASSERT_EQ(offered[0].grouped.size(), 1);
  const auto &command = offered[0].grouped[0];
  EXPECT_EQ(command.id, "plugin:pad/xbox");
  EXPECT_EQ(command.type, client_commands::type_e::action);
  EXPECT_EQ(command.action, "test.switch");
  EXPECT_EQ(command.args, (std::vector<std::string> {"xbox"}));
  EXPECT_FALSE(command.close_menu);
  EXPECT_TRUE(command.cmd.empty());
  EXPECT_TRUE(command.env.empty());

  const auto listed = find_plugin(plugins::list(), "pad");
  EXPECT_EQ(listed["client_commands"][0]["action"], "test.switch");
  EXPECT_EQ(listed["client_commands"][0]["script"], "");
}

TEST_F(PluginsTest, CurrentOfferAppliesActionStatus) {
  write_plugin(builtin_dir, "pad", {
                                     {"id", "pad"},
                                     {"name", "Pad"},
                                     {"client_commands", json::parse(R"([
                                       {"id": "xbox", "label": "Xbox", "action": "test.switch", "args": ["xbox"]},
                                       {"id": "ds", "label": "DualSense", "action": "test.switch", "args": ["dualsense"]},
                                       {"id": "top", "label": "Top", "top_level": true, "action": "test.other"}
                                     ])")},
                                   });
  write_text(state_file, R"({"plugins":{"pad":{"installed":true,"active":true}}})");
  plugins::load(paths());

  // Without handlers the action commands are not offered at all
  auto offer = client_commands::current_offer("client-1");
  EXPECT_FALSE(client_commands::find(offer, "plugin:pad/xbox"));
  EXPECT_FALSE(client_commands::find(offer, "plugin:pad/top"));
  EXPECT_TRUE(offer.groups.empty());

  std::string status_client;
  client_commands::register_action(
    "test.switch",
    [](const client_commands::run_context_t &, const std::vector<std::string> &) {
      return client_commands::action_result_t {};
    },
    [&status_client](const client_commands::run_context_t &context, const std::vector<std::string> &args) {
      status_client = context.client_uuid;
      client_commands::action_display_t display;
      if (args.at(0) == "xbox") {
        display.icon = "material:check";
        display.label = "Xbox (active)";
      } else {
        display.hidden = context.client_uuid == "client-2";
      }
      return display;
    }
  );
  client_commands::register_action("test.other", [](const client_commands::run_context_t &, const std::vector<std::string> &) {
    return client_commands::action_result_t {};
  });

  offer = client_commands::current_offer("client-1");
  EXPECT_EQ(status_client, "client-1");
  ASSERT_EQ(offer.groups.size(), 1);
  ASSERT_EQ(offer.groups[0].commands.size(), 2);
  EXPECT_EQ(offer.groups[0].commands[0].label, "Xbox (active)");
  EXPECT_EQ(offer.groups[0].commands[0].icon, "material:check");
  EXPECT_EQ(offer.groups[0].commands[1].label, "DualSense");
  const auto top = client_commands::find(offer, "plugin:pad/top");
  ASSERT_TRUE(top);
  EXPECT_EQ(top->label, "Top");  // no status callback: shown as defined

  // A status can hide a command for one client
  offer = client_commands::current_offer("client-2");
  ASSERT_EQ(offer.groups.size(), 1);
  EXPECT_EQ(offer.groups[0].commands.size(), 1);
  EXPECT_FALSE(client_commands::find(offer, "plugin:pad/ds"));

  client_commands::unregister_action("test.switch");
  client_commands::unregister_action("test.other");
}

TEST_F(PluginsTest, ResolvedOptionsCombineOverrides) {
  write_plugin(builtin_dir, "pad", {
                                     {"id", "pad"},
                                     {"options", json::parse(R"([
                                       {"id": "controller", "type": "choice", "default": "automatic", "choices": ["automatic", "xbox", "dualsense"]},
                                       {"id": "level", "type": "number", "default": 1}
                                     ])")},
                                   });
  write_plugin(builtin_dir, "off", {{"id", "off"}});
  write_text(state_file, R"({"plugins":{
    "pad":{"installed":true,"active":true,"options":{"level":2}},
    "off":{"installed":true,"active":false}
  }})");
  plugins::load(paths());

  auto options = plugins::resolved_options("pad", nullptr, {});
  ASSERT_TRUE(options);
  EXPECT_EQ((*options)["controller"], "automatic");
  EXPECT_EQ((*options)["level"], 2);

  options = plugins::resolved_options("pad", json::parse(R"({"pad":{"controller":"xbox"}})"), {});
  ASSERT_TRUE(options);
  EXPECT_EQ((*options)["controller"], "xbox");

  EXPECT_FALSE(plugins::resolved_options("off", nullptr, {}));
  EXPECT_FALSE(plugins::resolved_options("missing", nullptr, {}));
}

#ifdef _WIN32
/**
 * @brief Fixture with a folder holding a plugin under development.
 */
class PluginsImportTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    source = root / "dev" / "my-plugin";
    write_text(source / "plugin.json", R"({"id": "my-plugin", "name": "Mine", "scripts": {"install": "install.ps1"}, "options": [{"id": "level", "type": "number", "default": 1}]})");
    write_text(source / "install.ps1", "exit 0\n");
    write_text(source / "lib" / "helper.txt", "help\n");
    write_text(source / ".git" / "config", "secret\n");
    write_text(source / ".env", "secret\n");
    plugins::load(paths());
  }

  /**
   * @brief Import the fixture's folder or another one.
   *
   * @param from Folder to import.
   * @return Outcome of the import.
   */
  plugins::result_e import(const fs::path &from) {
    return plugins::import_folder(from, id, updated, error);
  }

  fs::path source;  ///< Folder holding the plugin under development.
  std::string id;  ///< Imported plugin's ID.
  bool updated = false;  ///< Whether the import replaced a plugin.
  std::string error;  ///< Why the import was rejected.
};

TEST_F(PluginsImportTest, ANewPluginIsCopiedInAndNotInstalled) {
  ASSERT_EQ(import(source), plugins::result_e::ok) << error;
  EXPECT_EQ(id, "my-plugin");
  EXPECT_FALSE(updated);

  const auto target = custom_dir / "my-plugin";
  EXPECT_EQ(read_text(target / "install.ps1"), "exit 0\n");
  EXPECT_EQ(read_text(target / "lib" / "helper.txt"), "help\n");
  EXPECT_FALSE(fs::exists(target / ".git"));
  EXPECT_FALSE(fs::exists(target / ".env"));

  const auto plugin = find_plugin(plugins::list(), "my-plugin");
  EXPECT_EQ(plugin["name"], "Mine");
  EXPECT_EQ(plugin["builtin"], false);
  EXPECT_EQ(plugin["installed"], false);
  EXPECT_EQ(plugin["origin"], source.string());
  EXPECT_EQ(plugins::load_state(state_file).at("my-plugin").origin, source.string());

  // Nothing is left behind where the copy was prepared
  for (const auto &entry : fs::directory_iterator(data_dir)) {
    EXPECT_FALSE(entry.path().filename().string().starts_with('.')) << entry.path();
  }
}

TEST_F(PluginsImportTest, ImportingAgainReplacesTheFilesAndKeepsTheState) {
  ASSERT_EQ(import(source), plugins::result_e::ok) << error;
  ASSERT_EQ(plugins::start_task("my-plugin", plugins::action_e::install, error, true), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  ASSERT_EQ(plugins::configure("my-plugin", std::nullopt, json {{"level", 7}}, error), plugins::result_e::ok) << error;

  write_text(source / "plugin.json", R"({"id": "my-plugin", "name": "Mine 2", "scripts": {"install": "install.ps1"}, "options": [{"id": "level", "type": "number", "default": 1}]})");
  fs::remove_all(source / "lib");
  write_text(source / "new.txt", "new\n");

  ASSERT_EQ(import(source), plugins::result_e::ok) << error;
  EXPECT_TRUE(updated);
  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin" / "lib"));
  EXPECT_TRUE(fs::exists(custom_dir / "my-plugin" / "new.txt"));

  const auto plugin = find_plugin(plugins::list(), "my-plugin");
  EXPECT_EQ(plugin["name"], "Mine 2");
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["active"], true);
  EXPECT_EQ(plugin["config"]["level"], 7);
}

TEST_F(PluginsImportTest, UpdatesAPluginCopiedInByHandWhereItIs) {
  write_plugin(custom_dir, "by-hand", {{"id", "my-plugin"}});
  plugins::rescan();
  ASSERT_EQ(import(source), plugins::result_e::ok) << error;
  EXPECT_TRUE(updated);
  EXPECT_TRUE(fs::exists(custom_dir / "by-hand" / "install.ps1"));
  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin"));
}

TEST_F(PluginsImportTest, ABadFolderChangesNothing) {
  ASSERT_EQ(import(source), plugins::result_e::ok) << error;
  const auto installed = read_text(custom_dir / "my-plugin" / "plugin.json");

  EXPECT_EQ(import("relative/folder"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("enter its full path")) << error;
  EXPECT_EQ(import(root / "nowhere"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("was not found")) << error;

  fs::create_directories(root / "empty");
  EXPECT_EQ(import(root / "empty"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no plugin.json")) << error;

  write_text(root / "broken" / "plugin.json", "{ broken");
  EXPECT_EQ(import(root / "broken"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("couldn't read plugin.json")) << error;

  // The manifest names a script that the folder doesn't have
  write_text(source / "plugin.json", R"({"id": "my-plugin", "scripts": {"do": "missing.ps1"}})");
  EXPECT_EQ(import(source), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("does not exist")) << error;

  EXPECT_EQ(read_text(custom_dir / "my-plugin" / "plugin.json"), installed);
}

TEST_F(PluginsImportTest, CannotReplaceABundledPluginOrAnotherPluginsFolder) {
  write_plugin(builtin_dir, "bundled", {{"id", "bundled"}});
  write_plugin(custom_dir, "taken", {{"id", "someone-else"}});
  plugins::rescan();

  write_text(root / "dev" / "b" / "plugin.json", R"({"id": "bundled"})");
  EXPECT_EQ(import(root / "dev" / "b"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("a bundled plugin already uses")) << error;

  write_text(root / "dev" / "t" / "plugin.json", R"({"id": "taken"})");
  EXPECT_EQ(import(root / "dev" / "t"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("another plugin is in the folder")) << error;
  EXPECT_EQ(find_plugin(plugins::list(), "someone-else")["id"], "someone-else");
}

TEST_F(PluginsImportTest, CannotImportThePluginsOwnFolder) {
  ASSERT_EQ(import(source), plugins::result_e::ok) << error;
  EXPECT_EQ(import(custom_dir / "my-plugin"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("already where Sunshine loads")) << error;
  EXPECT_TRUE(fs::exists(custom_dir / "my-plugin" / "plugin.json"));
}

TEST_F(PluginsImportTest, ReplacesALeftoverFolderNoPluginOwns) {
  write_text(custom_dir / "my-plugin" / "plugin.json", "{ broken");
  plugins::rescan();
  ASSERT_EQ(import(source), plugins::result_e::ok) << error;
  EXPECT_FALSE(updated);
  EXPECT_EQ(read_text(custom_dir / "my-plugin" / "install.ps1"), "exit 0\n");
}

TEST_F(PluginsImportTest, RefusesLinksInsideTheFolder) {
  std::error_code ec;
  fs::create_symlink(source / "install.ps1", source / "link.ps1", ec);
  if (ec) {
    GTEST_SKIP() << "creating links needs more rights: " << ec.message();
  }
  EXPECT_EQ(import(source), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("is a link")) << error;
  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin"));
}

TEST_F(PluginsImportTest, WaitsForARunningOperation) {
  write_plugin(builtin_dir, "other", full_manifest("other"));
  plugins::rescan();
  std::promise<void> release;
  auto released = release.get_future().share();
  plugins::set_script_runner_for_testing([released](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &, std::stop_token) {
    released.wait();
    return 0;
  });
  ASSERT_EQ(plugins::start_task("other", plugins::action_e::install, error), plugins::result_e::ok) << error;

  EXPECT_EQ(import(source), plugins::result_e::busy);
  EXPECT_EQ(error, "another plugin operation is still running");
  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin"));

  release.set_value();
  plugins::wait_for_task();
  EXPECT_EQ(import(source), plugins::result_e::ok) << error;
}

TEST_F(PluginsTest, LoadingCreatesTheCustomFolder) {
  fs::remove_all(custom_dir);
  plugins::load(paths());
  EXPECT_TRUE(fs::is_directory(custom_dir));
}

TEST_F(PluginsTest, TheGuideIsNextToTheBundledPluginsAndIsNotAPlugin) {
  write_plugin(builtin_dir, "p", {{"id", "p"}});
  write_text(builtin_dir / "PLUGIN_GUIDE.md", "# Guide\n");
  plugins::load(paths());
  EXPECT_EQ(plugins::guide_file(), builtin_dir / "PLUGIN_GUIDE.md");
  EXPECT_EQ(plugins::list().size(), 1);
}

TEST(PluginsBundledTest, TheGuideStandsOnItsOwn) {
  // It's read in the web UI, where links to the other documentation pages would lead nowhere
  const auto guide = read_text(fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "PLUGIN_GUIDE.md");
  ASSERT_FALSE(guide.empty());
  EXPECT_TRUE(guide.starts_with("# "));
  EXPECT_TRUE(guide.contains("## Notes for coding agents"));
  EXPECT_FALSE(std::regex_search(guide, std::regex(R"(\]\([^)]*\.md)"))) << "links to another documentation page";
  EXPECT_FALSE(guide.contains("[!")) << "uses an alert the web UI doesn't render";
}

TEST(PluginsBundledTest, NyrnaManifestIsValid) {
  // The bundled plugins sit next to the shaders in the source tree
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "nyrna";
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(read_text(dir / "plugin.json")), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  ASSERT_EQ(manifest->client_commands.size(), 1);
  EXPECT_EQ(manifest->client_commands[0].label, "Suspend");
  EXPECT_TRUE(manifest->client_commands[0].top_level);
  EXPECT_TRUE(manifest->client_commands[0].elevated);
}

TEST(PluginsBundledTest, LatencyTestManifestIsValid) {
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "latency-test";
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(read_text(dir / "plugin.json")), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->id, "latency-test");
  EXPECT_EQ(manifest->user_writable, std::vector<std::string> {"session-trace"});  // The session trace script writes there, and only there
  ASSERT_EQ(manifest->actions.size(), 1);
  EXPECT_EQ(manifest->actions[0].script, "launch.ps1");
  ASSERT_EQ(manifest->client_commands.size(), 2);
  EXPECT_EQ(manifest->client_commands[0].script, "start.ps1");
  EXPECT_EQ(manifest->client_commands[0].programs, (std::vector<std::string> {"explorer"}));  // only offered from the desktop
  EXPECT_EQ(manifest->client_commands[1].programs, (std::vector<std::string> {"latency-test"}));
}

TEST(PluginsBundledTest, XgpadManifestIsValid) {
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "xgpad";
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(read_text(dir / "plugin.json")), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->id, "xgpad");
  EXPECT_TRUE(manifest->idle_only);  // A stream may be using the driver
  EXPECT_TRUE(manifest->uninstall_with_sunshine);  // Uninstalling Sunshine removes the driver
  EXPECT_EQ(manifest->scripts.install, "install.ps1");
  EXPECT_EQ(manifest->scripts.uninstall, "uninstall.ps1");
  EXPECT_TRUE(manifest->scripts.do_script.empty());  // It only installs the driver; nothing runs for streams
  EXPECT_TRUE(fs::exists(dir / "xgpad-driver.ps1"));

  // Clients switch their controllers through an action Sunshine handles
  ASSERT_EQ(manifest->client_commands.size(), 2);
  for (const auto &command : manifest->client_commands) {
    EXPECT_EQ(command.action, "xgpad.set_profile");
    EXPECT_TRUE(command.script.empty());
    EXPECT_FALSE(command.top_level);
  }
  EXPECT_EQ(manifest->client_commands[0].args, (std::vector<std::string> {"xbox"}));
  EXPECT_EQ(manifest->client_commands[1].args, (std::vector<std::string> {"dualsense"}));

  // The controller type option, read by Sunshine when it creates a pad
  ASSERT_EQ(manifest->options.size(), 1);
  EXPECT_EQ(manifest->options[0].id, "controller");
  EXPECT_EQ(manifest->options[0].default_value, "automatic");
  ASSERT_EQ(manifest->options[0].choices.size(), 3);
  EXPECT_EQ(manifest->options[0].choices[1].value, "xbox");
  EXPECT_EQ(manifest->options[0].choices[2].value, "dualsense");
}

TEST(PluginsBundledTest, VirtualHidManifestIsValid) {
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "virtual-hid";
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(read_text(dir / "plugin.json")), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->id, "virtual-hid");
  EXPECT_FALSE(manifest->default_active);  // The home page recommends it to those who have the driver
  EXPECT_EQ(manifest->scripts.status, "status.ps1");
  EXPECT_TRUE(manifest->scripts.install.empty());
  EXPECT_EQ(manifest->user_writable, std::vector<std::string> {"."});  // The status script writes to the data folder
  EXPECT_FALSE(plugins::per_stream(*manifest));
  ASSERT_TRUE(manifest->panel);
  EXPECT_EQ(manifest->panel->port, 0);  // The panel only calls Sunshine's own API
}

TEST(PluginsBundledTest, VirtualHidStatusScriptUsesTheSupportedDriverVersion) {
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "virtual-hid";
  const auto script = read_text(dir / "status.ps1");
  EXPECT_TRUE(script.contains(std::format("$minimumVersion = '{}'", LIBVIRTUALHID_MINIMUM_VERSION))) << "update $minimumVersion in status.ps1";
}

TEST(PluginsBundledTest, HdrControlManifestIsValid) {
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "hdr-control";
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(read_text(dir / "plugin.json")), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->id, "hdr-control");
  EXPECT_EQ(manifest->user_writable, std::vector<std::string> {"."});  // The scripts run as the signed-in user write to the data folder
  EXPECT_FALSE(manifest->elevated);  // Color profile settings belong to the signed-in user
  EXPECT_FALSE(manifest->scripts.connect_script.empty());
  ASSERT_EQ(manifest->options.size(), 4);
  const auto &hdr = manifest->options[0];
  EXPECT_EQ(hdr.id, "hdr");
  EXPECT_EQ(hdr.default_value, "unchanged");  // The display device configuration or Virtual Display may set it
  ASSERT_EQ(hdr.choices.size(), 4);
  EXPECT_EQ(hdr.choices[1].value, "client");  // The same choices as Virtual Display's HDR option
  EXPECT_EQ(hdr.choices[2].value, "on");
  EXPECT_EQ(hdr.choices[3].value, "off");
  EXPECT_TRUE(plugins::is_overridable(hdr));
  const auto &profile = manifest->options[1];
  EXPECT_EQ(profile.choices_script, "choices.ps1");
  EXPECT_EQ(profile.default_value, "");
  EXPECT_TRUE(plugins::is_overridable(profile));
  EXPECT_TRUE(fs::is_regular_file(dir / "hdr.ps1"));
  ASSERT_EQ(manifest->client_commands.size(), 1);
  const auto &toggle = manifest->client_commands[0];
  EXPECT_EQ(toggle.id, "toggle_hdr");
  EXPECT_EQ(toggle.label, "Toggle HDR");
  EXPECT_TRUE(toggle.top_level);
  EXPECT_FALSE(toggle.elevated);  // HDR mode and color profiles belong to the signed-in user's session
  EXPECT_EQ(toggle.script, "toggle.ps1");
}

TEST(PluginsBundledTest, VirtualDisplayManifestIsValid) {
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "virtual-display";
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(read_text(dir / "plugin.json")), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->id, "virtual-display");
  EXPECT_FALSE(manifest->elevated);  // Display settings belong to the signed-in user's session
  EXPECT_TRUE(manifest->manages_display);  // Sunshine's own display device configuration would undo its changes
  EXPECT_EQ(manifest->scripts.connect_script, "resume.ps1");
  EXPECT_TRUE(manifest->scripts.disconnect_script.empty());  // The display stays while no client is connected
  const auto reapply = std::ranges::find(manifest->options, "reapply_on_resume", &plugins::option_t::id);
  ASSERT_NE(reapply, manifest->options.end());
  EXPECT_EQ(reapply->default_value, true);
  const auto exclusive = std::ranges::find(manifest->options, "exclusive", &plugins::option_t::id);
  ASSERT_NE(exclusive, manifest->options.end());
  EXPECT_EQ(exclusive->default_value, true);
  const auto multiplier = std::ranges::find(manifest->options, "fps_multiplier", &plugins::option_t::id);
  ASSERT_NE(multiplier, manifest->options.end());
  EXPECT_EQ(multiplier->default_value, 4);
}

TEST(PluginsBundledTest, DisplayManagerManifestIsValid) {
  const fs::path dir = fs::path(SUNSHINE_SHADERS_DIR).parent_path().parent_path() / "plugins" / "display-manager";
  std::string error;
  auto manifest = plugins::parse_manifest(json::parse(read_text(dir / "plugin.json")), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->id, "display-manager");
  EXPECT_EQ(manifest->user_writable, std::vector<std::string> {"."});  // The scripts run as the signed-in user write to the data folder
  EXPECT_FALSE(manifest->elevated);  // Display settings belong to the signed-in user's session
  EXPECT_TRUE(manifest->manages_display);  // Sunshine's own display device configuration would undo its changes
  EXPECT_FALSE(manifest->scripts.undo_script.empty());
  ASSERT_EQ(manifest->options.size(), 3);
  const auto &display = manifest->options[0];
  EXPECT_EQ(display.id, "display");
  EXPECT_EQ(display.default_value, "");  // Don't change: the current primary display
  EXPECT_EQ(display.choices_script, "choices.ps1");
  EXPECT_TRUE(plugins::is_overridable(display));
  EXPECT_EQ(manifest->options[1].id, "exclusive");  // The same option IDs as Virtual Display
  EXPECT_EQ(manifest->options[2].id, "new_desktop");
  EXPECT_TRUE(fs::is_regular_file(dir / "display.ps1"));
  EXPECT_TRUE(fs::is_regular_file(dir / "desktop.ps1"));
}
#endif

/**
 * @brief Fixture that imports plugins from URLs served by a fake fetcher.
 */
class PluginsUrlImportTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    plugins::load(paths());
    fs::create_directories(data_dir);  // so tests can check nothing is left in it
    plugins::set_fetcher_for_testing([this](const std::string &url, std::size_t max_bytes, std::chrono::seconds timeout, std::string &body, std::string &final_url, std::string &fetch_error) {
      fetched.push_back(url);
      limits.push_back(max_bytes);
      timeouts.push_back(timeout);
      const auto it = served.find(url);
      if (it == served.end()) {
        fetch_error = std::format("couldn't download {}: the server answered 404", url);
        return false;
      }
      body = it->second.first;
      final_url = it->second.second.empty() ? url : it->second.second;
      return true;
    });
  }

  /**
   * @brief Serve a response.
   *
   * @param url Address requested.
   * @param body Response.
   * @param redirected_to Address the response comes from after redirects, or empty for `url`.
   */
  void serve(const std::string &url, const std::string &body, const std::string &redirected_to = {}) {
    served[url] = {body, redirected_to};
  }

  /**
   * @brief Build a zip of a plugin in a top-level folder.
   *
   * @param version Version in its manifest.
   * @return Contents of the zip file.
   */
  static std::string plugin_zip(const std::string &version) {
    const json manifest = {{"id", "my-plugin"}, {"name", "Mine"}, {"version", version}, {"scripts", {{"install", "install.ps1"}}}};
    return make_zip({
      {"my-plugin/", ""},
      {"my-plugin/plugin.json", manifest.dump()},
      {"my-plugin/install.ps1", "exit 0\n", false},
      {"my-plugin/lib/helper.txt", std::string(5000, 'h')},
      {"my-plugin/empty.txt", ""},
    });
  }

  /**
   * @brief Serve a feed and its zip file.
   *
   * @param feed Address of the feed.
   * @param zip Contents of the zip file, served at `https://example.com/my-plugin.zip`.
   * @param version Version in the feed.
   */
  void serve_feed(const std::string &feed, const std::string &zip, const std::string &version = "1.0.0") {
    serve(feed, json {{"version", version}, {"url", "https://example.com/my-plugin.zip"}, {"sha256", sha256_of(zip)}}.dump());
    serve("https://example.com/my-plugin.zip", zip);
  }

  /**
   * @brief Import from a URL.
   *
   * @param url Address to import.
   * @return Outcome of the import.
   */
  plugins::result_e import(const std::string &url) {
    error.clear();
    return plugins::import_url(url, id, updated, error);
  }

  std::map<std::string, std::pair<std::string, std::string>> served;  ///< Responses and where they come from, by URL.
  std::vector<std::string> fetched;  ///< URLs requested.
  std::vector<std::size_t> limits;  ///< Size limit of each request.
  std::vector<std::chrono::seconds> timeouts;  ///< Time limit of each request.
  std::string id;  ///< Imported plugin's ID.
  bool updated = false;  ///< Whether the import replaced a plugin.
  std::string error;  ///< Why the import was rejected.
};

TEST_F(PluginsUrlImportTest, FeedUrls) {
  EXPECT_EQ(plugins::feed_url("https://github.com/me/my-plugin", error), "https://github.com/me/my-plugin/releases/latest/download/latest.json");
  EXPECT_EQ(plugins::feed_url("https://GitHub.com/me/my-plugin.git/", error), "https://github.com/me/my-plugin/releases/latest/download/latest.json");
  EXPECT_EQ(plugins::feed_url("https://github.com/me/my-plugin/raw/main/latest.json", error), "https://github.com/me/my-plugin/raw/main/latest.json");
  EXPECT_EQ(plugins::feed_url("https://github.com/me/my-plugin?tab=readme", error), "https://github.com/me/my-plugin?tab=readme");
  EXPECT_EQ(plugins::feed_url("https://example.com/plugins/latest.json", error), "https://example.com/plugins/latest.json");

  for (const auto *url : {"http://example.com/latest.json", "ftp://example.com/latest.json", "example.com/latest.json", "not a url", ""}) {
    error.clear();
    EXPECT_EQ(plugins::feed_url(url, error), std::nullopt) << url;
    EXPECT_TRUE(error.contains("isn't an https:// address")) << error;
  }
}

TEST_F(PluginsUrlImportTest, ImportsTheLatestReleaseOfAGitHubRepository) {
  const auto zip = plugin_zip("1.0.0");
  // GitHub redirects the latest release to the tagged one, which the zip's relative address is resolved against
  serve("https://github.com/me/my-plugin/releases/latest/download/latest.json", json {{"version", "1.0.0"}, {"url", "my-plugin.zip"}, {"sha256", boost::to_upper_copy(sha256_of(zip))}}.dump(), "https://github.com/me/my-plugin/releases/download/v1.0.0/latest.json");
  serve("https://github.com/me/my-plugin/releases/download/v1.0.0/my-plugin.zip", zip);

  ASSERT_EQ(import("https://github.com/me/my-plugin"), plugins::result_e::ok) << error;
  EXPECT_EQ(id, "my-plugin");
  EXPECT_FALSE(updated);
  EXPECT_EQ(limits, (std::vector<std::size_t> {64 * 1024, 20 * 1024 * 1024}));
  EXPECT_EQ(timeouts, (std::vector<std::chrono::seconds> {60s, 60s}));

  const auto target = custom_dir / "my-plugin";
  EXPECT_EQ(read_text(target / "install.ps1"), "exit 0\n");
  EXPECT_EQ(read_text(target / "lib" / "helper.txt"), std::string(5000, 'h'));
  EXPECT_EQ(read_text(target / "empty.txt"), "");

  const auto feed = "https://github.com/me/my-plugin/releases/latest/download/latest.json"s;
  const auto plugin = find_plugin(plugins::list(), "my-plugin");
  EXPECT_EQ(plugin["version"], "1.0.0");
  EXPECT_EQ(plugin["installed"], false);
  EXPECT_EQ(plugin["origin"], feed);
  EXPECT_EQ(plugins::load_state(state_file).at("my-plugin").origin, feed);

  // Nothing is left behind where the download was extracted
  for (const auto &entry : fs::directory_iterator(data_dir)) {
    EXPECT_FALSE(entry.path().filename().string().starts_with('.')) << entry.path();
  }
}

TEST_F(PluginsUrlImportTest, ImportingAgainUpdatesThePluginAndKeepsItsState) {
  const auto feed = "https://example.com/latest.json"s;
  serve_feed(feed, plugin_zip("1.0.0"));
  ASSERT_EQ(import(feed), plugins::result_e::ok) << error;
  ASSERT_EQ(plugins::start_task("my-plugin", plugins::action_e::install, error, true), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  // A zip with plugin.json at its top level
  const json manifest = {{"id", "my-plugin"}, {"name", "Mine 2"}, {"version", "2.0.0"}, {"scripts", {{"install", "install.ps1"}}}};
  serve_feed(feed, make_zip({{"plugin.json", manifest.dump()}, {"install.ps1", "exit 0\n"}}), "2.0.0");
  ASSERT_EQ(import(feed), plugins::result_e::ok) << error;
  EXPECT_TRUE(updated);
  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin" / "lib"));

  const auto plugin = find_plugin(plugins::list(), "my-plugin");
  EXPECT_EQ(plugin["name"], "Mine 2");
  EXPECT_EQ(plugin["active"], true);
  EXPECT_EQ(plugin["needs_reinstall"], true);
  EXPECT_EQ(plugin["origin"], feed);
}

TEST_F(PluginsUrlImportTest, AFailedDownloadChangesNothing) {
  EXPECT_EQ(import("https://example.com/latest.json"), plugins::result_e::unavailable);
  EXPECT_TRUE(error.contains("the server answered 404")) << error;

  serve("https://example.com/latest.json", json {{"version", "1.0.0"}, {"url", "my-plugin.zip"}, {"sha256", std::string(64, 'a')}}.dump());
  EXPECT_EQ(import("https://example.com/latest.json"), plugins::result_e::unavailable);
  EXPECT_EQ(fetched.back(), "https://example.com/my-plugin.zip");
  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin"));

  EXPECT_EQ(import("http://example.com/latest.json"), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("isn't an https:// address")) << error;
}

TEST_F(PluginsUrlImportTest, RejectsFeedsWithoutAVersionZipAndChecksum) {
  const auto feed = "https://example.com/latest.json"s;
  const auto sha = std::string(64, 'a');
  const auto expect_rejected = [&](const std::string &body, const std::string &message) {
    serve(feed, body);
    EXPECT_EQ(import(feed), plugins::result_e::invalid) << body;
    EXPECT_TRUE(error.contains(message)) << body << ": " << error;
  };
  expect_rejected("not json", "isn't a plugin update feed");
  expect_rejected(json {{"version", "1.0.0"}, {"url", "a.zip"}}.dump(), "isn't a plugin update feed");
  expect_rejected(json {{"version", 1}, {"url", "a.zip"}, {"sha256", sha}}.dump(), "isn't a plugin update feed");
  expect_rejected(json {{"version", ""}, {"url", "a.zip"}, {"sha256", sha}}.dump(), "needs a \"version\"");
  expect_rejected(json {{"version", "1.0.0"}, {"url", "a.zip"}, {"sha256", "abc"}}.dump(), "64 hex digits");
  expect_rejected(json {{"version", "1.0.0"}, {"url", "a.zip"}, {"sha256", std::string(64, 'g')}}.dump(), "64 hex digits");
  expect_rejected(json {{"version", "1.0.0"}, {"url", "http://example.com/a.zip"}, {"sha256", sha}}.dump(), "isn't an https:// address");
  EXPECT_EQ(fetched.size(), 7);  // never the zip
}

TEST_F(PluginsUrlImportTest, RejectsAZipThatDoesntMatchItsFeed) {
  const auto feed = "https://example.com/latest.json"s;
  const auto zip = plugin_zip("1.0.0");
  serve(feed, json {{"version", "1.0.0"}, {"url", "https://example.com/my-plugin.zip"}, {"sha256", sha256_of(zip + "x")}}.dump());
  serve("https://example.com/my-plugin.zip", zip);
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("doesn't match the SHA-256")) << error;

  serve_feed(feed, zip, "1.1.0");
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("the feed says version 1.1.0, but the plugin's plugin.json says version 1.0.0")) << error;

  serve_feed(feed, make_zip({{"plugin.json", R"({"id": "my-plugin"})"}}), "1.1.0");
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("says version nothing")) << error;

  serve_feed(feed, make_zip({{"readme.txt", "hi"}}));
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no plugin.json at its top level")) << error;

  serve_feed(feed, make_zip({{"a/plugin.json", "{}"}, {"b/plugin.json", "{}"}}));
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no plugin.json at its top level")) << error;

  serve_feed(feed, make_zip({{"a/readme.txt", "hi"}}));
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no plugin.json at its top level")) << error;

  serve_feed(feed, make_zip({}));
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no plugin.json at its top level")) << error;

  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin"));
  for (const auto &entry : fs::directory_iterator(data_dir)) {
    EXPECT_FALSE(entry.path().filename().string().starts_with('.')) << entry.path();
  }
}

/**
 * @brief A zip file `import_url()` must refuse, and why.
 */
struct bad_zip_t {
  const char *name;  ///< Stable parameter name.
  std::function<std::string()> zip;  ///< Builds the zip file.
  const char *expected_error;  ///< Text expected in the error.
};

/**
 * @brief Parameterized fixture for zip files that can't be imported.
 */
class PluginsBadZipTest: public PluginsUrlImportTest, public testing::WithParamInterface<bad_zip_t> {};

TEST_P(PluginsBadZipTest, IsRefused) {
  const auto feed = "https://example.com/latest.json"s;
  serve_feed(feed, GetParam().zip());
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains(GetParam().expected_error)) << error;
  EXPECT_TRUE(error.starts_with("https://example.com/my-plugin.zip: ")) << error;
  EXPECT_FALSE(fs::exists(custom_dir / "my-plugin"));
  EXPECT_FALSE(fs::exists(root / "evil.txt"));
  for (const auto &entry : fs::directory_iterator(data_dir)) {
    EXPECT_FALSE(entry.path().filename().string().starts_with('.')) << entry.path();
  }
}

/**
 * @brief Build a zip whose entries are valid apart from one, which follows a plugin.json.
 *
 * @param entry The entry.
 * @return Contents of the zip file.
 */
std::string zip_with(const zip_entry_t &entry) {
  return make_zip({{"plugin.json", R"({"id": "my-plugin", "version": "1.0.0"})"}, entry});
}

INSTANTIATE_TEST_SUITE_P(
  BadZips,
  PluginsBadZipTest,
  testing::Values(
    bad_zip_t {"NotAZip", [] {
                 return std::string("this is not a zip file at all, just some text");
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"TooShort", [] {
                 return std::string("PK");
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"Truncated", [] {
                 const auto zip = zip_with({"a.txt", "aaaa"});
                 return zip.substr(0, 40) + zip.substr(zip.size() - 29);
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"MoreEntriesThanItHolds", [] {
                 return make_zip({{"plugin.json", "{}"}}, 2);
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"Zip64", [] {
                 return make_zip({{"plugin.json", "{}"}}, 0xFFFF);
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"TooManyFiles", [] {
                 return make_zip({{"plugin.json", "{}"}}, 10001);
               },
               "the limit is 10000 files"},
    bad_zip_t {"TooManyBytes", [] {
                 return make_zip({{"plugin.json", "{}"}, {"big.bin", "x", false, 20, 0, 0, std::nullopt, 300u * 1024 * 1024}});
               },
               "the limit is 256 MB"},
    bad_zip_t {"ParentFolder", [] {
                 return zip_with({"../evil.txt", "evil"});
               },
               "would be extracted outside the plugin's folder"},
    bad_zip_t {"ParentFolderWithBackslashes", [] {
                 return zip_with({"lib\\..\\..\\evil.txt", "evil"});
               },
               "would be extracted outside the plugin's folder"},
    bad_zip_t {"AbsolutePath", [] {
                 return zip_with({"/evil.txt", "evil"});
               },
               "would be extracted outside the plugin's folder"},
    bad_zip_t {"Drive", [] {
                 return zip_with({"C:/evil.txt", "evil"});
               },
               "would be extracted outside the plugin's folder"},
    bad_zip_t {"Stream", [] {
                 return zip_with({"plugin.json:evil", "evil"});
               },
               "would be extracted outside the plugin's folder"},
    bad_zip_t {"Link", [] {
                 return zip_with({"link", "/etc/passwd", false, 3 << 8, 0120777u << 16});
               },
               "is a link, which can't be imported"},
    bad_zip_t {"Encrypted", [] {
                 return zip_with({"secret.txt", "secret", true, 20, 0, 1});
               },
               "is encrypted"},
    bad_zip_t {"OtherCompression", [] {
                 return zip_with({"a.txt", "aaaa", false, 20, 0, 0, std::uint16_t {12}});
               },
               "uses a compression method other than deflate"},
    bad_zip_t {"BadCrc", [] {
                 return zip_with({"a.txt", "aaaa", true, 20, 0, 0, std::nullopt, std::nullopt, 1234u});
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"StoredSizeMismatch", [] {
                 return zip_with({"a.txt", "aaaa", false, 20, 0, 0, std::nullopt, 3u});
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"LargerThanItSays", [] {
                 return zip_with({"a.txt", std::string(1000, 'a'), true, 20, 0, 0, std::nullopt, 10u});
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"NotDeflated", [] {
                 return zip_with({"a.txt", "aaaa", false, 20, 0, 0, std::uint16_t {Z_DEFLATED}});
               },
               "isn't a zip file, or it's damaged"},
    bad_zip_t {"FileWhereAFolderIs", [] {
                 return make_zip({{"plugin.json", R"({"id": "my-plugin", "version": "1.0.0"})"}, {"lib", "file"}, {"lib/a.txt", "a"}});
               },
               "couldn't extract 'lib/a.txt'"},
    bad_zip_t {"FolderWhereAFileIs", [] {
                 return make_zip({{"plugin.json", R"({"id": "my-plugin", "version": "1.0.0"})"}, {"lib", "file"}, {"lib/", ""}});
               },
               "couldn't extract 'lib/'"}
  ),
  [](const testing::TestParamInfo<bad_zip_t> &info) {
    return std::string {info.param.name};
  }
);

TEST_F(PluginsUrlImportTest, BadOffsetsInTheZipAreRefused) {
  const auto feed = "https://example.com/latest.json"s;
  auto zip = zip_with({"a.txt", "aaaa"});
  const auto directory = zip.rfind("PK\x01\x02");
  ASSERT_NE(directory, std::string::npos);

  // The last entry's local header is somewhere past the end of the file
  auto bad_local = zip;
  bad_local[directory + 42 + 3] = '\x7F';
  serve_feed(feed, bad_local);
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("damaged")) << error;

  // The last entry's data runs past the end of the file
  auto bad_size = zip;
  bad_size[directory + 20 + 3] = '\x7F';
  serve_feed(feed, bad_size);
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("damaged")) << error;

  // The last entry's name runs past the central directory
  auto bad_name = zip;
  bad_name[directory + 28 + 1] = '\x7F';
  serve_feed(feed, bad_name);
  EXPECT_EQ(import(feed), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("damaged")) << error;
}

#ifdef _WIN32
TEST_F(PluginsUrlImportTest, ImportsAZipMadeWithCompressArchive) {
  // What the plugin guide tells authors to run, in Windows PowerShell 5.1
  const auto source = root / "dev" / "my-plugin";
  write_text(source / "plugin.json", R"({"id": "my-plugin", "version": "1.0.0", "scripts": {"install": "install.ps1"}})");
  write_text(source / "install.ps1", "exit 0\n");
  write_text(source / "lib" / "deep" / "helper.txt", std::string(3000, 'h'));
  const auto zip_file = root / "dev" / "my-plugin.zip";
  const auto command = std::format(R"(powershell.exe -NoProfile -NonInteractive -Command "Compress-Archive -Path '{}\*' -DestinationPath '{}'")", source.string(), zip_file.string());
  ASSERT_EQ(std::system(command.c_str()), 0) << command;

  serve_feed("https://example.com/latest.json", read_text(zip_file));
  ASSERT_EQ(import("https://example.com/latest.json"), plugins::result_e::ok) << error;
  EXPECT_EQ(read_text(custom_dir / "my-plugin" / "install.ps1"), "exit 0\n");
  EXPECT_EQ(read_text(custom_dir / "my-plugin" / "lib" / "deep" / "helper.txt"), std::string(3000, 'h'));
}
#endif

TEST_F(PluginsUrlImportTest, TheRealFetcherReportsWhatWentWrong) {
  plugins::reset_fetcher_for_testing();
  // Nothing listens on port 1
  EXPECT_EQ(import("https://127.0.0.1:1/latest.json"), plugins::result_e::unavailable);
  EXPECT_TRUE(error.contains("couldn't download https://127.0.0.1:1/latest.json")) << error;
}

/**
 * @brief Build a zip of a plugin with plugin.json at its top level.
 *
 * @param id Plugin ID.
 * @param version Version in its manifest.
 * @return Contents of the zip file.
 */
std::string flat_plugin_zip(const std::string &id, const std::string &version) {
  return make_zip({{"plugin.json", json {{"id", id}, {"version", version}}.dump()}});
}

TEST_F(PluginsUrlImportTest, CheckingForUpdatesReadsTheFeedOfEachPluginImportedFromAUrl) {
  // A bundled plugin, even with a URL recorded, updates with Sunshine
  write_plugin(builtin_dir, "bundled", {{"id", "bundled"}, {"version", "1.0.0"}});
  write_text(state_file, R"({"plugins": {"bundled": {"origin": "https://example.com/bundled.json"}}})");
  plugins::load(paths());

  const auto feed = "https://example.com/latest.json"s;
  serve_feed(feed, plugin_zip("1.0.0"));
  ASSERT_EQ(import(feed), plugins::result_e::ok) << error;
  serve_feed("https://example.com/other.json", flat_plugin_zip("other", "1.0.0"));
  ASSERT_EQ(import("https://example.com/other.json"), plugins::result_e::ok) << error;
  served.erase("https://example.com/other.json");
  write_text(root / "dev" / "folder" / "plugin.json", R"({"id": "folder", "version": "1.0.0"})");
  ASSERT_EQ(plugins::import_folder(root / "dev" / "folder", id, updated, error), plugins::result_e::ok) << error;

  auto list = plugins::list();
  EXPECT_TRUE(find_plugin(list, "my-plugin")["update"].is_null());
  EXPECT_EQ(find_plugin(list, "my-plugin")["update_available"], false);

  serve(feed, json {{"version", "2.0.0"}, {"url", "my-plugin-2.zip"}, {"sha256", std::string(64, 'a')}}.dump());
  fetched.clear();
  timeouts.clear();
  const auto summary = plugins::check_for_updates();
  EXPECT_EQ(summary.checked, 2);
  EXPECT_EQ(summary.available, 1);
  EXPECT_EQ(summary.failed, 1);
  // Only the feeds: nothing is downloaded until the plugin is updated
  EXPECT_EQ(std::set<std::string>(fetched.begin(), fetched.end()), (std::set<std::string> {feed, "https://example.com/other.json"}));
  EXPECT_EQ(timeouts, (std::vector<std::chrono::seconds> {20s, 20s}));

  list = plugins::list();
  const auto mine = find_plugin(list, "my-plugin");
  EXPECT_EQ(mine["update"]["version"], "2.0.0");
  EXPECT_EQ(mine["update"]["error"], "");
  EXPECT_EQ(mine["update_available"], true);
  const auto other = find_plugin(list, "other");
  EXPECT_EQ(other["update"]["version"], "");
  EXPECT_TRUE(other["update"]["error"].get<std::string>().contains("the server answered 404")) << other["update"];
  EXPECT_EQ(other["update_available"], false);
  EXPECT_TRUE(find_plugin(list, "folder")["update"].is_null());
  EXPECT_TRUE(find_plugin(list, "bundled")["update"].is_null());

  // Restarting forgets what was found
  plugins::load(paths());
  EXPECT_TRUE(find_plugin(plugins::list(), "my-plugin")["update"].is_null());
}

TEST_F(PluginsUrlImportTest, UpdatingDownloadsTheLatestVersionFromTheFeed) {
  const auto feed = "https://example.com/latest.json"s;
  serve_feed(feed, plugin_zip("1.0.0"));
  ASSERT_EQ(import(feed), plugins::result_e::ok) << error;
  ASSERT_EQ(plugins::start_task("my-plugin", plugins::action_e::install, error, true), plugins::result_e::ok) << error;
  plugins::wait_for_task();

  serve_feed(feed, plugin_zip("2.0.0"), "2.0.0");
  ASSERT_EQ(plugins::check_for_updates().available, 1);
  ASSERT_EQ(plugins::update("my-plugin", error), plugins::result_e::ok) << error;

  auto plugin = find_plugin(plugins::list(), "my-plugin");
  EXPECT_EQ(plugin["version"], "2.0.0");
  EXPECT_EQ(plugin["active"], true);
  EXPECT_EQ(plugin["needs_reinstall"], true);
  EXPECT_TRUE(plugin["update"].is_null());
  EXPECT_EQ(plugin["origin"], feed);

  // Up to date now
  const auto summary = plugins::check_for_updates();
  EXPECT_EQ(summary.checked, 1);
  EXPECT_EQ(summary.available, 0);
  plugin = find_plugin(plugins::list(), "my-plugin");
  EXPECT_EQ(plugin["update"]["version"], "2.0.0");
  EXPECT_EQ(plugin["update_available"], false);
}

TEST_F(PluginsUrlImportTest, UpdatingRefusesPluginsItCantUpdate) {
  EXPECT_EQ(plugins::update("missing", error), plugins::result_e::not_found);
  EXPECT_EQ(error, "plugin 'missing' not found");

  write_plugin(builtin_dir, "bundled", {{"id", "bundled"}, {"name", "Bundled"}});
  plugins::rescan();
  EXPECT_EQ(plugins::update("bundled", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("is bundled with Sunshine")) << error;

  write_text(root / "dev" / "folder" / "plugin.json", R"({"id": "folder", "name": "Folder"})");
  ASSERT_EQ(plugins::import_folder(root / "dev" / "folder", id, updated, error), plugins::result_e::ok) << error;
  EXPECT_EQ(plugins::update("folder", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("'Folder' wasn't imported from a URL")) << error;

  // The feed now holds another plugin
  const auto feed = "https://example.com/latest.json"s;
  serve_feed(feed, plugin_zip("1.0.0"));
  ASSERT_EQ(import(feed), plugins::result_e::ok) << error;
  serve_feed(feed, flat_plugin_zip("someone-else", "2.0.0"), "2.0.0");
  EXPECT_EQ(plugins::update("my-plugin", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("the feed now holds the plugin 'someone-else' rather than 'my-plugin'")) << error;
  EXPECT_FALSE(fs::exists(custom_dir / "someone-else"));

  served.clear();
  EXPECT_EQ(plugins::update("my-plugin", error), plugins::result_e::unavailable);
  EXPECT_TRUE(error.contains("the server answered 404")) << error;
  EXPECT_EQ(find_plugin(plugins::list(), "my-plugin")["version"], "1.0.0");
}

TEST_F(PluginsUrlImportTest, APluginRemovedWhileCheckingIsLeftOut) {
  const auto feed = "https://example.com/latest.json"s;
  serve_feed(feed, plugin_zip("1.0.0"));
  ASSERT_EQ(import(feed), plugins::result_e::ok) << error;

  plugins::set_fetcher_for_testing([this](const std::string &, std::size_t, std::chrono::seconds, std::string &body, std::string &, std::string &) {
    fs::remove_all(custom_dir / "my-plugin");
    plugins::rescan();
    body = json {{"version", "2.0.0"}, {"url", "a.zip"}, {"sha256", std::string(64, 'a')}}.dump();
    return true;
  });
  const auto summary = plugins::check_for_updates();
  EXPECT_EQ(summary.checked, 0);
  EXPECT_EQ(summary.available, 0);
}

TEST(PluginsVersionTest, VersionsCompareNumberByNumber) {
  EXPECT_TRUE(plugins::is_newer_version("1.10.0", "1.9.0"));
  EXPECT_TRUE(plugins::is_newer_version("2", "1.9.9"));
  EXPECT_TRUE(plugins::is_newer_version("1.0.1", "1.0"));
  EXPECT_FALSE(plugins::is_newer_version("1.9.0", "1.10.0"));
  EXPECT_FALSE(plugins::is_newer_version("1.0.0", "1.0"));
  EXPECT_FALSE(plugins::is_newer_version("1.0.0", "1.0.0"));
  for (const auto *odd : {"", "1.x", "1..2", "v2.0.0", "2.0.0-beta", "99999999999"}) {
    EXPECT_FALSE(plugins::is_newer_version(odd, "1.0.0")) << odd;
    EXPECT_FALSE(plugins::is_newer_version("1.0.0", odd)) << odd;
  }
}

TEST_F(PluginsTest, APluginForANewerSunshineIsTurnedDown) {
  std::string manifest_error;
  EXPECT_TRUE(plugins::parse_manifest({{"id", "p"}, {"requires_api", plugins::PLUGIN_API}}, builtin_dir, true, manifest_error)) << manifest_error;
  // Whatever else it has that this Sunshine doesn't know
  EXPECT_FALSE(plugins::parse_manifest({{"id", "p"}, {"requires_api", plugins::PLUGIN_API + 1}, {"scripts", 5}}, builtin_dir, true, manifest_error));
  EXPECT_TRUE(manifest_error.contains("needs a newer version of Sunshine")) << manifest_error;
  for (const json &bad : {json(0), json("1"), json(1.5)}) {
    EXPECT_FALSE(plugins::parse_manifest({{"id", "p"}, {"requires_api", bad}}, builtin_dir, true, manifest_error));
    EXPECT_TRUE(manifest_error.contains("'requires_api' must be")) << manifest_error;
  }
}

/**
 * @brief Fixture with a bundled plugin, `tool` 1.0.0, and a catalog of updates.
 */
class PluginsUpdateTest: public PluginsUrlImportTest {
protected:
  static constexpr auto CATALOG = "https://example.com/latest/catalog.json";  ///< Address of the catalog.
  static constexpr auto RELEASE = "https://example.com/r1/";  ///< Where the catalog redirects to, with the zip files.

  void SetUp() override {
    PluginsUrlImportTest::SetUp();
    write_plugin(builtin_dir, "tool", manifest("1.0.0"));
    write_plugin(builtin_dir, "other", {{"id", "other"}, {"version", "1.0.0"}});
    plugins::load(paths());
    plugins::set_catalog_url_for_testing(CATALOG);
  }

  /**
   * @brief Manifest of the `tool` plugin.
   *
   * @param version Its version.
   * @return Manifest JSON.
   */
  static json manifest(const std::string &version) {
    return {{"id", "tool"}, {"name", "Tool"}, {"version", version}, {"scripts", {{"install", "install.ps1"}, {"undo", "undo.ps1"}}}};
  }

  /**
   * @brief Serve a catalog with one plugin and its zip file.
   *
   * @param node Manifest in the zip file.
   * @param version Version in the catalog.
   * @param id Plugin ID in the catalog.
   * @param requires_api Level of plugin support in the catalog.
   */
  void serve_catalog(const json &node, const std::string &version, const std::string &id = "tool", int requires_api = 1) {
    const auto zip = make_zip({{"plugin.json", node.dump()}, {"install.ps1", "new\n"}, {"undo.ps1", "new\n"}});
    serve(CATALOG, json {{"plugins", {{id, {{"version", version}, {"url", "tool.zip"}, {"sha256", sha256_of(zip)}, {"requires_api", requires_api}}}, {"broken", {{"version", "9.0.0"}}}}}}.dump(), std::string {RELEASE} + "catalog.json");
    serve(std::string {RELEASE} + "tool.zip", zip);
  }

  /**
   * @brief Return what the plugin list says about `tool`.
   *
   * @return Its entry.
   */
  static json tool() {
    return find_plugin(plugins::list(), "tool");
  }
};

TEST_F(PluginsUpdateTest, ABundledPluginIsUpdatedFromTheCatalogAndGoesBack) {
  ASSERT_EQ(plugins::start_task("tool", plugins::action_e::install, error, true), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_TRUE(plugins::can_check_for_updates());
  EXPECT_TRUE(plugins::update_check_due());

  serve_catalog(manifest("1.2.0"), "1.2.0");
  const auto summary = plugins::check_for_updates();
  EXPECT_EQ(summary.checked, 1);
  EXPECT_EQ(summary.available, 1);
  EXPECT_EQ(summary.failed, 0);
  EXPECT_EQ(summary.catalog_error, "");
  EXPECT_EQ(fetched, std::vector<std::string> {CATALOG});
  EXPECT_FALSE(plugins::update_check_due());
  EXPECT_EQ(tool()["update_available"], true);
  EXPECT_EQ(tool()["update"]["version"], "1.2.0");
  EXPECT_TRUE(find_plugin(plugins::list(), "other")["update"].is_null());

  ASSERT_EQ(plugins::update("tool", error), plugins::result_e::ok) << error;
  auto plugin = tool();
  EXPECT_EQ(plugin["version"], "1.2.0");
  EXPECT_EQ(plugin["bundled_version"], "1.0.0");
  EXPECT_EQ(plugin["builtin"], true);
  EXPECT_EQ(plugin["active"], true);
  EXPECT_EQ(plugin["needs_reinstall"], true);
  EXPECT_EQ(plugin["update_available"], false);
  EXPECT_EQ(read_text(updates_dir / "tool" / "install.ps1"), "new\n");
  EXPECT_EQ(read_text(builtin_dir / "tool" / "plugin.json"), manifest("1.0.0").dump(2));

  // Its scripts run from the update
  calls.clear();
  ASSERT_EQ(plugins::start_task("tool", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  ASSERT_EQ(calls.size(), 1);
  EXPECT_TRUE(calls[0].command.contains("updates")) << calls[0].command;
  EXPECT_EQ(tool()["needs_reinstall"], false);

  // A restart keeps it, and there's nothing newer
  plugins::load(paths());
  EXPECT_EQ(tool()["version"], "1.2.0");
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("'Tool' is up to date")) << error;

  ASSERT_EQ(plugins::use_bundled("tool", error), plugins::result_e::ok) << error;
  plugin = tool();
  EXPECT_EQ(plugin["version"], "1.0.0");
  EXPECT_EQ(plugin["bundled_version"], "");
  EXPECT_EQ(plugin["needs_reinstall"], true);
  EXPECT_FALSE(fs::exists(updates_dir / "tool"));
  EXPECT_EQ(plugins::use_bundled("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no update to remove")) << error;
  EXPECT_EQ(plugins::use_bundled("missing", error), plugins::result_e::not_found);

  for (const auto &entry : fs::directory_iterator(data_dir)) {
    EXPECT_FALSE(entry.path().filename().string().starts_with(".download")) << entry.path();
    EXPECT_FALSE(entry.path().filename().string().starts_with(".import")) << entry.path();
    EXPECT_FALSE(entry.path().filename().string().starts_with(".replaced")) << entry.path();
  }
}

TEST_F(PluginsUpdateTest, SunshinesOwnCopyWinsOnceItCatchesUp) {
  write_plugin(updates_dir, "tool", manifest("1.2.0"));
  plugins::load(paths());
  ASSERT_EQ(tool()["version"], "1.2.0");

  write_plugin(builtin_dir, "tool", manifest("1.2.0"));
  plugins::load(paths());
  EXPECT_EQ(tool()["version"], "1.2.0");
  EXPECT_EQ(tool()["bundled_version"], "");
  EXPECT_FALSE(fs::exists(updates_dir / "tool"));
}

TEST_F(PluginsUpdateTest, AnUpdateThatCantBeUsedIsPassedOver) {
  // For a newer Sunshine: kept, in case that one comes back
  auto newer = manifest("3.0.0");
  newer["requires_api"] = plugins::PLUGIN_API + 1;
  write_plugin(updates_dir, "tool", newer);
  // Of another plugin than its folder says
  write_plugin(updates_dir, "other", manifest("3.0.0"));
  plugins::load(paths());
  EXPECT_EQ(tool()["version"], "1.0.0");
  EXPECT_EQ(find_plugin(plugins::list(), "other")["version"], "1.0.0");
  EXPECT_TRUE(fs::exists(updates_dir / "tool"));
}

TEST_F(PluginsUpdateTest, AnUpdateForANewerSunshineIsNotOffered) {
  serve_catalog(manifest("1.2.0"), "1.2.0", "tool", plugins::PLUGIN_API + 1);
  EXPECT_EQ(plugins::check_for_updates().available, 0);
  EXPECT_EQ(tool()["update_available"], false);
  EXPECT_EQ(tool()["update"]["needs_newer_sunshine"], true);
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("needs a newer version of Sunshine")) << error;
  EXPECT_EQ(tool()["version"], "1.0.0");
}

TEST_F(PluginsUpdateTest, AnOlderVersionInTheCatalogIsNotAnUpdate) {
  serve_catalog(manifest("0.9.0"), "0.9.0");
  EXPECT_EQ(plugins::check_for_updates().available, 0);
  EXPECT_EQ(tool()["update_available"], false);
}

TEST_F(PluginsUpdateTest, ScriptsAreNotReplacedWhileTheyMayRun) {
  serve_catalog(manifest("1.2.0"), "1.2.0");
  bool streaming = true;
  bool app = false;
  plugins::set_stream_check([&streaming]() {
    return streaming;
  });
  plugins::set_app_check([&app]() {
    return app;
  });
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::busy);
  EXPECT_TRUE(error.contains("while a stream or its app is running")) << error;
  EXPECT_TRUE(fetched.empty());

  // Paused: quitting runs the undo script
  streaming = false;
  app = true;
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::busy);

  // A stream that starts during the download
  app = false;
  const auto zip = served.at(std::string {RELEASE} + "tool.zip").first;
  const auto catalog = served.at(CATALOG).first;
  plugins::set_fetcher_for_testing([&](const std::string &url, std::size_t, std::chrono::seconds, std::string &body, std::string &final_url, std::string &) {
    app = url.ends_with(".zip");
    body = app ? zip : catalog;
    final_url = std::string {RELEASE} + "catalog.json";
    return true;
  });
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::busy);
  EXPECT_EQ(tool()["version"], "1.0.0");

  app = false;
  plugins::set_app_check({});
  ASSERT_EQ(plugins::update("tool", error), plugins::result_e::ok) << error;
  streaming = true;
  EXPECT_EQ(plugins::use_bundled("tool", error), plugins::result_e::busy);
  EXPECT_EQ(tool()["version"], "1.2.0");

  // Another plugin's install
  streaming = false;
  std::promise<void> release;
  auto released = release.get_future().share();
  plugins::set_script_runner_for_testing([released](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &, std::stop_token) {
    released.wait();
    return 0;
  });
  ASSERT_EQ(plugins::start_task("tool", plugins::action_e::install, error), plugins::result_e::ok) << error;
  const auto result = plugins::use_bundled("tool", error);
  release.set_value();
  plugins::wait_for_task();
  EXPECT_EQ(result, plugins::result_e::busy);
  EXPECT_TRUE(error.contains("another plugin operation")) << error;
}

TEST_F(PluginsUpdateTest, ADownloadThatIsNotWhatTheCatalogSaysIsRefused) {
  serve_catalog({{"id", "someone-else"}, {"version", "1.2.0"}}, "1.2.0");
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("the download is 'someone-else' version 1.2.0")) << error;

  serve_catalog(manifest("1.1.0"), "1.2.0");
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("the download is 'tool' version 1.1.0")) << error;

  serve_catalog({{"id", "Not Valid"}}, "1.2.0");
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("invalid plugin id")) << error;

  serve_catalog(manifest("1.2.0"), "1.2.0");
  served[std::string {RELEASE} + "tool.zip"].first += "x";
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("doesn't match the SHA-256")) << error;

  served.erase(std::string {RELEASE} + "tool.zip");
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::unavailable);
  EXPECT_EQ(tool()["version"], "1.0.0");
  EXPECT_FALSE(fs::exists(updates_dir / "tool"));

  // The folder for updates can't be made
  serve_catalog(manifest("1.2.0"), "1.2.0");
  write_text(updates_dir, "a file");
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("couldn't put the plugin in place")) << error;
}

TEST_F(PluginsUpdateTest, ACatalogThatCantBeReadIsReportedOnce) {
  auto summary = plugins::check_for_updates();
  EXPECT_TRUE(summary.catalog_error.contains("the server answered 404")) << summary.catalog_error;
  EXPECT_EQ(summary.checked, 0);
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::unavailable);

  for (const auto *body : {"not json", "[]", R"({"plugins": 5})"}) {
    serve(CATALOG, body);
    summary = plugins::check_for_updates();
    EXPECT_TRUE(summary.catalog_error.contains("isn't a plugin catalog")) << body;
  }
  EXPECT_TRUE(tool()["update"].is_null());
}

TEST_F(PluginsUpdateTest, WithoutACatalogBundledPluginsUpdateWithSunshine) {
  serve_catalog(manifest("1.2.0"), "1.2.0", "something-else");
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("is bundled with Sunshine")) << error;

  plugins::set_catalog_url_for_testing({});
  fetched.clear();
  EXPECT_FALSE(plugins::can_check_for_updates());
  EXPECT_FALSE(plugins::update_check_due());
  EXPECT_EQ(plugins::check_for_updates().checked, 0);
  EXPECT_EQ(plugins::update("tool", error), plugins::result_e::invalid);
  EXPECT_TRUE(fetched.empty());

  // A plugin imported from a URL has its own feed
  serve_feed("https://example.com/mine.json", plugin_zip("1.0.0"));
  ASSERT_EQ(import("https://example.com/mine.json"), plugins::result_e::ok) << error;
  EXPECT_TRUE(plugins::can_check_for_updates());
}

TEST_F(PluginsTest, TheClientsOfferShowsTopLevelCommandsWithTheMenusOwn) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"name", "Plugin"},
                                   {"client_commands", json::parse(R"([{"id": "top", "label": "Top", "top_level": true, "steps": [[27]]}, {"id": "grouped", "label": "Grouped", "steps": [[27]]}])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  write_text(root / "client_commands.json", R"({"commands": [{"id": "own", "label": "Own", "type": "keys", "steps": [[27]]}]})");
  client_commands::set_file_for_testing(root / "client_commands.json");
  const auto offer = client_commands::current_offer();
  client_commands::set_file_for_testing({});

  ASSERT_EQ(offer.commands.size(), 2);
  EXPECT_EQ(offer.commands[0].id, "own");
  EXPECT_EQ(offer.commands[1].id, "plugin:p/top");
  ASSERT_EQ(offer.groups.size(), 1);
  EXPECT_EQ(offer.groups[0].kind, "plugin");
  EXPECT_EQ(offer.groups[0].label, "Plugin");
  ASSERT_EQ(offer.groups[0].commands.size(), 1);
  EXPECT_EQ(offer.groups[0].commands[0].id, "plugin:p/grouped");
}


TEST_F(PluginsTest, AStatusFileChangesACommandWhileItExists) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"client_commands", json::parse(R"([{"id": "toggle", "label": "Suspend", "icon": "material:pause", "steps": [[27]], "status_file": "menu.json"}])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  auto command = [] {
    return plugins::offered_client_commands({}).at(0).grouped.at(0);
  };
  EXPECT_EQ(command().label, "Suspend");

  write_text(data_dir / "p" / "menu.json", R"j({"label": "Resume (Notepad)", "icon": "material:play_arrow"})j");
  EXPECT_EQ(command().label, "Resume (Notepad)");
  EXPECT_EQ(command().icon, "material:play_arrow");

  // Only what it sets, and only when it's readable
  write_text(data_dir / "p" / "menu.json", R"({"label": ""})");
  EXPECT_EQ(command().label, "Suspend");
  EXPECT_EQ(command().icon, "material:pause");
  write_text(data_dir / "p" / "menu.json", "[]");
  EXPECT_EQ(command().label, "Suspend");
  write_text(data_dir / "p" / "menu.json", "{ broken");
  EXPECT_EQ(command().label, "Suspend");

  fs::remove(data_dir / "p" / "menu.json");
  EXPECT_EQ(command().label, "Suspend");
  EXPECT_EQ(find_plugin(plugins::list(), "p")["client_commands"][0]["status_file"], "menu.json");
}

TEST_F(PluginsTest, StatusFilesMustBeInTheDataDirectory) {
  for (const auto *name : {"../menu.json", "sub/menu.json", "C:menu.json", ".hidden"}) {
    std::string error;
    json manifest = {{"id", "p"}, {"client_commands", json::array({{{"id", "a"}, {"steps", json::parse("[[27]]")}, {"status_file", name}}})}};
    EXPECT_FALSE(plugins::parse_manifest(manifest, builtin_dir, true, error)) << name;
    EXPECT_TRUE(error.contains("'status_file' must be a file name")) << name << ": " << error;
  }
}


TEST_F(PluginsTest, TheUsersLabelAndIconReplaceThePluginsUntilAStatusFileDoes) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"client_commands", json::parse(R"([
                                     {"id": "toggle", "label": "Suspend", "icon": "material:pause", "steps": [[27]], "status_file": "menu.json"},
                                     {"id": "other", "label": "Other", "icon": "material:star", "steps": [[27]]}
                                   ])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const client_commands::plugin_overrides_t overrides {{"p/toggle", {"Pause Game", "material:bedtime"}}, {"p/other", {"", "material:bolt"}}, {"q/toggle", {"Not This", ""}}};
  auto commands = [&] {
    return plugins::offered_client_commands({}, overrides).at(0).grouped;
  };
  EXPECT_EQ(commands()[0].label, "Pause Game");
  EXPECT_EQ(commands()[0].icon, "material:bedtime");

  // Only what's set
  EXPECT_EQ(commands()[1].label, "Other");
  EXPECT_EQ(commands()[1].icon, "material:bolt");

  // The status file shows what the command will do next
  write_text(data_dir / "p" / "menu.json", R"({"label": "Resume", "icon": "material:play_arrow"})");
  EXPECT_EQ(commands()[0].label, "Resume");
  EXPECT_EQ(commands()[0].icon, "material:play_arrow");
  fs::remove(data_dir / "p" / "menu.json");

  // Without any, the plugin's own
  EXPECT_EQ(plugins::offered_client_commands({}).at(0).grouped[0].label, "Suspend");
}

TEST_F(PluginsTest, TheUsersChoiceOfClosingTheMenuReplacesThePlugins) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"client_commands", json::parse(R"([
                                     {"id": "closes", "steps": [[27]]},
                                     {"id": "stays", "steps": [[27]], "close_menu": false}
                                   ])")},
                                 });
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto close_menu = [](const client_commands::plugin_overrides_t &overrides) {
    std::vector<bool> out;
    for (const auto &command : plugins::offered_client_commands({}, overrides).at(0).grouped) {
      out.push_back(command.close_menu);
    }
    return out;
  };
  client_commands::plugin_override_t keep_open;
  keep_open.close_menu = false;
  client_commands::plugin_override_t close;
  close.close_menu = true;
  client_commands::plugin_override_t label_only;
  label_only.label = "Renamed";

  // Without one, or with one that doesn't set it, the plugin's
  EXPECT_EQ(close_menu({}), (std::vector<bool> {true, false}));
  EXPECT_EQ(close_menu({{"p/closes", label_only}, {"p/stays", label_only}}), (std::vector<bool> {true, false}));

  // Either way round
  EXPECT_EQ(close_menu({{"p/closes", keep_open}, {"p/stays", close}}), (std::vector<bool> {false, true}));
}

TEST_F(PluginsTest, AStatusScriptThatKeepsTheMenuOpenIsWaitedFor) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"client_commands", json::parse(R"([
                                     {"id": "status_open", "script": "toggle.ps1", "status_file": "menu.json", "close_menu": false},
                                     {"id": "status_closes", "script": "toggle.ps1", "status_file": "menu.json"},
                                     {"id": "plain_open", "script": "run.ps1", "close_menu": false},
                                     {"id": "keys_open", "steps": [[27]], "status_file": "keys.json", "close_menu": false}
                                   ])")},
                                 });
  write_text(builtin_dir / "p" / "toggle.ps1", "exit 0\n");
  write_text(builtin_dir / "p" / "run.ps1", "exit 0\n");
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  const auto waits = [](const client_commands::plugin_overrides_t &overrides) {
    std::vector<bool> out;
    for (const auto &command : plugins::offered_client_commands({}, overrides).at(0).grouped) {
      out.push_back(command.finish_wait > 0ms);
    }
    return out;
  };

  // Only a script with a status file, and only while the menu stays open after it
  EXPECT_EQ(waits({}), (std::vector<bool> {true, false, false, false}));

  // The user's choice of keeping the menu open counts, either way round
  client_commands::plugin_override_t keep_open;
  keep_open.close_menu = false;
  client_commands::plugin_override_t close;
  close.close_menu = true;
  EXPECT_EQ(waits({{"p/status_open", close}, {"p/status_closes", keep_open}}), (std::vector<bool> {false, true, false, false}));
}

TEST_F(PluginsTest, AMuteFileMutesTheStreamsAudio) {
  write_plugin(builtin_dir, "p", {
                                   {"id", "p"},
                                   {"mute_stream_file", "mute.json"},
                                   {"client_commands", json::parse(R"([
                                     {"id": "toggle", "script": "toggle.ps1"},
                                     {"id": "keys", "steps": [[27]]}
                                   ])")},
                                 });
  write_plugin(builtin_dir, "q", {{"id", "q"}, {"client_commands", json::parse(R"([{"id": "run", "script": "run.ps1"}])")}});
  write_text(builtin_dir / "p" / "toggle.ps1", "exit 0\n");
  write_text(builtin_dir / "q" / "run.ps1", "exit 0\n");
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true},"q":{"installed":true,"active":true}}})");
  plugins::load(paths());
  const auto restore = util::fail_guard([]() {
    audio::set_stream_muted(false);
  });

  // No file, or one that doesn't say muted
  EXPECT_FALSE(plugins::stream_mute_requested());
  for (const auto *content : {R"({"muted": false})", R"({"muted": "yes"})", R"([true])", "not json"}) {
    write_text(data_dir / "p" / "mute.json", content);
    EXPECT_FALSE(plugins::stream_mute_requested()) << content;
  }

  write_text(data_dir / "p" / "mute.json", R"({"muted": true})");
  EXPECT_TRUE(plugins::stream_mute_requested());
  plugins::refresh_stream_mute();
  EXPECT_TRUE(audio::stream_muted());

  // Only a plugin that runs for streams
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":false},"q":{"installed":true,"active":true}}})");
  plugins::load(paths());
  EXPECT_FALSE(plugins::stream_mute_requested());
  plugins::refresh_stream_mute();
  EXPECT_FALSE(audio::stream_muted());

  // Its script commands are waited for, so the mute is read once they changed it; other plugins' aren't
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true},"q":{"installed":true,"active":true}}})");
  plugins::load(paths());
  const auto offered = plugins::offered_client_commands({});
  ASSERT_EQ(offered.size(), 2);
  EXPECT_GT(offered[0].grouped.at(0).finish_wait, 0ms);
  EXPECT_EQ(offered[0].grouped.at(1).finish_wait, 0ms);
  EXPECT_EQ(offered[1].grouped.at(0).finish_wait, 0ms);
}

TEST_F(PluginsTest, TheClientsOfferUsesTheSavedOverrides) {
  write_plugin(builtin_dir, "p", {{"id", "p"}, {"client_commands", json::parse(R"([{"id": "top", "label": "Top", "top_level": true, "steps": [[27]]}])")}});
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  write_text(root / "client_commands.json", R"({"plugin-commands": {"p/top": {"label": "Renamed"}}})");
  client_commands::set_file_for_testing(root / "client_commands.json");
  const auto offer = client_commands::current_offer();
  client_commands::set_file_for_testing({});

  ASSERT_EQ(offer.commands.size(), 1);
  EXPECT_EQ(offer.commands[0].id, "plugin:p/top");
  EXPECT_EQ(offer.commands[0].label, "Renamed");
}

namespace {
  /**
   * @brief Wait for a condition that a background thread brings about.
   *
   * @param condition Returns `true` once the wait is over.
   * @return `true` when the condition was met within five seconds.
   */
  bool eventually(const std::function<bool()> &condition) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!condition()) {
      if (std::chrono::steady_clock::now() > deadline) {
        return false;
      }
      std::this_thread::sleep_for(5ms);
    }
    return true;
  }

  /**
   * @brief A manifest with a do script, a client command and display management, at a given version.
   *
   * @param id Plugin ID.
   * @param version Plugin version.
   * @return Manifest JSON.
   */
  json versioned_manifest(const std::string &id, const std::string &version) {
    auto manifest = full_manifest(id);
    manifest["version"] = version;
    manifest["client_commands"] = json::parse(R"([{"id": "esc", "label": "Escape", "steps": [[27]]}])");
    return manifest;
  }

  /**
   * @brief Check whether a plugin's last operation finished with a status.
   *
   * @param id Plugin ID.
   * @param status Expected status.
   * @return `true` when the plugin has a task with that status.
   */
  bool task_is(const std::string &id, const std::string &status) {
    const auto task = find_plugin(plugins::list(), id)["task"];
    return !task.is_null() && task["status"] == status;
  }
}  // namespace

TEST_F(PluginsTest, InstallRecordsTheVersionAndUninstallClearsIt) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_EQ(plugins::load_state(state_file).at("p").installed_version, "1.2.3");
  auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["installed_version"], "1.2.3");
  EXPECT_EQ(plugin["needs_reinstall"], false);

  ASSERT_EQ(plugins::start_task("p", plugins::action_e::uninstall, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_EQ(plugins::load_state(state_file).at("p").installed_version, "");
  EXPECT_EQ(find_plugin(plugins::list(), "p")["installed_version"], "");
}

TEST_F(PluginsTest, LoadRecordsTheVersionOfInstallsFromBeforeVersionsWereKept) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  write_plugin(builtin_dir, "unversioned", {{"id", "unversioned"}});
  write_plugin(builtin_dir, "absent", full_manifest("absent"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true},"unversioned":{"installed":true},"gone":{"installed":true}}})");
  plugins::load(paths());

  const auto state = plugins::load_state(state_file);
  EXPECT_EQ(state.at("p").installed_version, "1.2.3");
  EXPECT_TRUE(state.at("p").active);
  EXPECT_EQ(state.at("unversioned").installed_version, "");
  EXPECT_EQ(state.at("gone").installed_version, "");
  EXPECT_FALSE(state.contains("absent"));
  EXPECT_EQ(find_plugin(plugins::list(), "p")["needs_reinstall"], false);
  EXPECT_TRUE(calls.empty());
}

TEST_F(PluginsTest, LoadLeavesTheStateFileAloneWhenNothingIsRecorded) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  const std::string saved = R"({"plugins":{"p":{"installed":true,"installed_version":"1.2.3"}}})";
  write_text(state_file, saved);
  plugins::load(paths());
  EXPECT_EQ(read_text(state_file), saved);
}

TEST_F(PluginsTest, LoadPreparesTheUserWritableFoldersOfInstalledPlugins) {
  auto manifest = full_manifest("p");
  manifest["user_writable"] = json::array({".", "session-trace", "cache/images"});
  write_plugin(builtin_dir, "p", manifest);
  auto other = full_manifest("other");
  other["user_writable"] = json::array({"session-trace"});
  write_plugin(builtin_dir, "other", other);
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"installed_version":"1.2.3"},"other":{"installed":false}}})");
  plugins::load(paths());

  EXPECT_TRUE(fs::is_directory(data_dir / "p" / "session-trace"));
  EXPECT_TRUE(fs::is_directory(data_dir / "p" / "cache" / "images"));
  EXPECT_FALSE(fs::exists(data_dir / "other"));
  EXPECT_TRUE(calls.empty());
#ifdef _WIN32
  EXPECT_TRUE(users_can_modify(data_dir / "p"));
  EXPECT_TRUE(users_can_modify(data_dir / "p" / "session-trace"));
#endif
}

TEST_F(PluginsTest, InstallPreparesTheUserWritableFoldersBeforeTheScriptRuns) {
  auto manifest = full_manifest("p");
  manifest["user_writable"] = json::array({"session-trace"});
  write_plugin(builtin_dir, "p", manifest);
  plugins::load(paths());
  bool existed_during_script = false;
  plugins::set_script_runner_for_testing([&](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &, std::stop_token) {
    existed_during_script = fs::is_directory(data_dir / "p" / "session-trace");
    // Like an install script that replaces the folder, which drops its explicit access
    fs::remove_all(data_dir / "p" / "session-trace");
    fs::create_directories(data_dir / "p" / "session-trace");
    return 0;
  });

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_TRUE(existed_during_script);
#ifdef _WIN32
  EXPECT_TRUE(users_can_modify(data_dir / "p" / "session-trace"));
#endif
}

TEST_F(PluginsTest, PrepareUserWritableReportsFoldersItCannotCreate) {
  std::string error;
  auto manifest = plugins::parse_manifest({{"id", "p"}, {"user_writable", json::array({"blocked/inner", "fine"})}}, builtin_dir, true, error);
  ASSERT_TRUE(manifest) << error;
  write_text(data_dir / "p" / "blocked", "a file where the folder should be");

  EXPECT_FALSE(plugins::prepare_user_writable(paths(), *manifest));
  EXPECT_TRUE(fs::is_directory(data_dir / "p" / "fine"));
}

#ifdef _WIN32
TEST_F(PluginsTest, GrantUsersModifyAddsTheAccessOnce) {
  const auto dir = root / "granted";
  fs::create_directories(dir);
  EXPECT_FALSE(users_can_modify(dir));
  EXPECT_EQ(explicit_users_aces(dir), 0);

  std::string error;
  ASSERT_TRUE(plugins::grant_users_modify(dir, error)) << error;
  EXPECT_TRUE(users_can_modify(dir));
  EXPECT_EQ(explicit_users_aces(dir), 1);

  // Files created inside inherit it
  write_text(dir / "inner" / "file.txt", "x");
  EXPECT_TRUE(users_can_modify(dir / "inner" / "file.txt"));

  ASSERT_TRUE(plugins::grant_users_modify(dir, error)) << error;
  EXPECT_EQ(explicit_users_aces(dir), 1);
}

TEST_F(PluginsTest, GrantUsersModifyFailsForAMissingFolder) {
  std::string error;
  EXPECT_FALSE(plugins::grant_users_modify(root / "missing", error));
  EXPECT_TRUE(error.contains("couldn't read the permissions")) << error;
}
#endif

TEST_F(PluginsTest, UninstallWithSunshineUninstallsTheInstalledPluginsThatAskInReverseOrder) {
  write_plugin(builtin_dir, "first", full_manifest("first", 50));
  write_plugin(builtin_dir, "second", full_manifest("second", 100));
  auto stays = full_manifest("stays", 75);
  stays.erase("uninstall_with_sunshine");
  write_plugin(builtin_dir, "stays", stays);
  write_plugin(builtin_dir, "absent", full_manifest("absent", 60));
  write_text(state_file, R"({"plugins":{"first":{"installed":true,"active":true,"installed_version":"1.2.3"},"second":{"installed":true,"installed_version":"1.2.3"},"stays":{"installed":true,"installed_version":"1.2.3"}}})");
  write_text(data_dir / "first" / "file.txt", "x");

  EXPECT_TRUE(plugins::uninstall_with_sunshine(paths(), recorder()));

  ASSERT_EQ(calls.size(), 2);
  EXPECT_TRUE(calls[0].command.contains("second")) << calls[0].command;
  EXPECT_TRUE(calls[1].command.contains("first")) << calls[1].command;
  EXPECT_TRUE(calls[0].command.contains("uninstall.ps1")) << calls[0].command;
  const auto state = plugins::load_state(state_file);
  EXPECT_FALSE(state.at("first").installed);
  EXPECT_FALSE(state.at("second").installed);
  EXPECT_TRUE(state.at("stays").installed);
  EXPECT_FALSE(fs::exists(data_dir / "first"));
}

TEST_F(PluginsTest, UninstallWithSunshineReportsAPluginThatStaysInstalled) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"installed_version":"1.2.3"}}})");
  runner_exit_code = 1;

  EXPECT_FALSE(plugins::uninstall_with_sunshine(paths(), recorder()));
  EXPECT_EQ(calls.size(), 1);
  EXPECT_TRUE(plugins::load_state(state_file).at("p").installed);
}

TEST_F(PluginsTest, RunScriptAsSunshineRunsTheCommandWithItsEnvironment) {
  const auto log_file = root / "run.log";
  write_text(log_file, "before\n");
#ifdef _WIN32
  const std::string command = "cmd.exe /c \"echo %PLUGIN_TEST_VALUE% & cd & exit 3\"";
#else
  const std::string command = "/bin/sh -c 'echo $PLUGIN_TEST_VALUE; pwd; exit 3'";
#endif

  const auto code = plugins::run_script_as_sunshine(command, true, {{"PLUGIN_TEST_VALUE", "from-the-env"}}, root, log_file, {});

  EXPECT_EQ(code, 3);
  const auto log = read_text(log_file);
  EXPECT_TRUE(log.starts_with("before\n")) << log;
  EXPECT_TRUE(log.contains("from-the-env")) << log;
  EXPECT_TRUE(log.contains(root.filename().string())) << log;
  // The variables are the script's alone: left in Sunshine's environment, they would reach every process it starts
  // later, such as another session's trace ID reaching a client command
  EXPECT_EQ(boost::this_process::environment().count("PLUGIN_TEST_VALUE"), 0);
}

TEST_F(PluginsTest, RunScriptAsSunshineStopsWhenAsked) {
#ifdef _WIN32
  const std::string command = "powershell.exe -NoProfile -Command Start-Sleep -Seconds 30";
#else
  const std::string command = "/bin/sh -c 'sleep 30'";
#endif
  std::stop_source stop;
  stop.request_stop();
  const auto started = std::chrono::steady_clock::now();
  EXPECT_EQ(plugins::run_script_as_sunshine(command, true, {}, root, root / "run.log", stop.get_token()), -1);
  EXPECT_LT(std::chrono::steady_clock::now() - started, 10s);
}

TEST_F(PluginsTest, RunScriptAsSunshineReportsWhatCannotRun) {
  EXPECT_EQ(plugins::run_script_as_sunshine("missing-plugin-test-program.exe", true, {}, root, root / "run.log", {}), -1);
#ifdef _WIN32
  const std::string succeeds = "cmd.exe /c exit 0";
#else
  const std::string succeeds = "/bin/true";
#endif
  EXPECT_EQ(plugins::run_script_as_sunshine(succeeds, true, {}, root, root / "run.log", {}), 0);
  EXPECT_EQ(plugins::run_script_as_sunshine(succeeds, true, {}, root, root / "missing" / "run.log", {}), -1);
}

TEST_F(PluginsTest, UninstallWithSunshineDoesNothingWithoutSuchPlugins) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  EXPECT_TRUE(plugins::uninstall_with_sunshine(paths(), [](auto &&...) {
    return 1;
  }));

  // The runner in use before is back
  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_EQ(calls.size(), 1);
}

TEST_F(PluginsTest, APluginThatNeedsAReinstallSitsOutUntilReinstalled) {
  const auto dir = write_plugin(custom_dir, "p", versioned_manifest("p", "1.2.3"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());

  auto plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["needs_reinstall"], true);
  EXPECT_EQ(plugin["installed_version"], "1.0.0");
  EXPECT_EQ(plugin["active"], true);
  EXPECT_TRUE(plugins::prep_cmds({}).empty());
  EXPECT_TRUE(plugins::offered_client_commands({}).empty());
  EXPECT_EQ(plugins::display_plugin({}), "");

  // A failed reinstall changes nothing
  runner_exit_code = 1;
  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["needs_reinstall"], true);
  EXPECT_EQ(plugin["installed"], true);
  EXPECT_EQ(plugin["task"]["status"], "failed");
  EXPECT_TRUE(plugins::prep_cmds({}).empty());

  // Reinstalling keeps the plugin active and brings it back
  runner_exit_code = 0;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  ASSERT_EQ(calls.size(), 2);
  EXPECT_EQ(calls[1].command, plugins::script_command(dir / "install.ps1"));
  plugin = find_plugin(plugins::list(), "p");
  EXPECT_EQ(plugin["needs_reinstall"], false);
  EXPECT_EQ(plugin["installed_version"], "1.2.3");
  EXPECT_EQ(plugin["active"], true);
  EXPECT_EQ(plugins::prep_cmds({}).size(), 1);
  EXPECT_EQ(plugins::offered_client_commands({}).size(), 1);
  EXPECT_EQ(plugins::display_plugin({}), "Plugin p");
}

TEST_F(PluginsTest, FailedBackgroundInstallIsReportedWithItsError) {
  auto manifest = full_manifest("p");
  manifest["default_active"] = true;
  write_plugin(builtin_dir, "p", manifest);
  plugins::load(paths());
  plugins::set_script_runner_for_testing([](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &log_file, std::stop_token) {
    std::ofstream {log_file, std::ios::app} << "Driver download failed\n";
    return 1;
  });
  std::mutex mutex;
  std::vector<std::string> reported;
  plugins::set_failure_callback([&](const std::string &id, const std::string &name, const std::string &detail) {
    std::scoped_lock lock {mutex};
    reported = {id, name, detail};
  });

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([&] {
    std::scoped_lock lock {mutex};
    return !reported.empty();
  }));
  plugins::cancel_task();
  EXPECT_EQ(reported, (std::vector<std::string> {"p", "Plugin p", "Driver download failed"}));
}

TEST_F(PluginsTest, FailedInstallFromTheWebUiIsNotReported) {
  write_plugin(builtin_dir, "p", full_manifest("p"));
  plugins::load(paths());
  runner_exit_code = 1;
  bool reported = false;
  plugins::set_failure_callback([&reported](const std::string &, const std::string &, const std::string &) {
    reported = true;
  });

  std::string error;
  ASSERT_EQ(plugins::start_task("p", plugins::action_e::install, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  EXPECT_TRUE(task_is("p", "failed"));
  EXPECT_FALSE(reported);
}

TEST_F(PluginsTest, UpdatedBundledPluginsAreReinstalledInOrderButCustomOnesAreNot) {
  auto first_manifest = versioned_manifest("first", "2.0.0");
  first_manifest["order"] = 10;
  const auto first = write_plugin(builtin_dir, "first", first_manifest);
  const auto second = write_plugin(builtin_dir, "second", versioned_manifest("second", "2.0.0"));
  write_plugin(builtin_dir, "current", versioned_manifest("current", "2.0.0"));
  write_plugin(builtin_dir, "uninstalled", versioned_manifest("uninstalled", "2.0.0"));
  write_plugin(custom_dir, "custom", versioned_manifest("custom", "2.0.0"));
  write_text(state_file, R"({"plugins":{
    "second":{"installed":true,"active":true,"installed_version":"1.0.0"},
    "first":{"installed":true,"active":false,"installed_version":"1.0.0"},
    "current":{"installed":true,"installed_version":"2.0.0"},
    "custom":{"installed":true,"active":true,"installed_version":"1.0.0"}
  }})");
  plugins::load(paths());
  std::atomic<int> changes = 0;
  plugins::set_change_callback([&changes]() {
    ++changes;
  });

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("first", "succeeded") && task_is("second", "succeeded");
  }));
  plugins::cancel_task();

  ASSERT_EQ(calls.size(), 2);
  EXPECT_EQ(calls[0].command, plugins::script_command(first / "install.ps1"));
  EXPECT_EQ(calls[1].command, plugins::script_command(second / "install.ps1"));
  EXPECT_EQ(changes, 2);

  const auto list = plugins::list();
  EXPECT_EQ(find_plugin(list, "first")["needs_reinstall"], false);
  EXPECT_EQ(find_plugin(list, "first")["active"], false);
  EXPECT_EQ(find_plugin(list, "second")["active"], true);
  EXPECT_EQ(find_plugin(list, "custom")["needs_reinstall"], true);
  EXPECT_EQ(find_plugin(list, "uninstalled")["installed"], false);
  EXPECT_TRUE(find_plugin(list, "current")["task"].is_null());
  EXPECT_EQ(plugins::load_state(state_file).at("second").installed_version, "2.0.0");
}

TEST_F(PluginsTest, ReinstallsThatNeedARestartRestartSunshineOnceAllAreDone) {
  write_plugin(builtin_dir, "first", versioned_manifest("first", "2.0.0"));
  auto second = versioned_manifest("second", "2.0.0");
  second["restart_after_change"] = false;
  write_plugin(builtin_dir, "second", second);
  write_text(state_file, R"({"plugins":{
    "first":{"installed":true,"active":true,"installed_version":"1.0.0"},
    "second":{"installed":true,"active":true,"installed_version":"1.0.0"}
  }})");
  plugins::load(paths());
  std::atomic<int> restarts = 0;
  std::atomic<bool> both_done_at_restart = false;
  plugins::set_restart_callback([&]() {
    both_done_at_restart = calls.size() == 2;
    ++restarts;
  });

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([&restarts] {
    return restarts > 0;
  }));
  plugins::load(paths());  // stops the reinstaller
  EXPECT_EQ(restarts, 1);
  EXPECT_TRUE(both_done_at_restart);
}

TEST_F(PluginsTest, ReinstallsThatDontNeedARestartOrFailDontRestartSunshine) {
  auto no_restart = versioned_manifest("no_restart", "2.0.0");
  no_restart["restart_after_change"] = false;
  write_plugin(builtin_dir, "no_restart", no_restart);
  write_text(state_file, R"({"plugins":{"no_restart":{"installed":true,"active":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  std::atomic<int> restarts = 0;
  plugins::set_restart_callback([&restarts]() {
    ++restarts;
  });

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("no_restart", "succeeded");
  }));
  std::this_thread::sleep_for(200ms);
  EXPECT_EQ(restarts, 0);

  // A failed reinstall of a plugin that needs a restart doesn't restart either
  write_plugin(builtin_dir, "failing", versioned_manifest("failing", "2.0.0"));
  write_text(state_file, R"({"plugins":{"failing":{"installed":true,"active":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  runner_exit_code = 1;
  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("failing", "failed");
  }));
  std::this_thread::sleep_for(200ms);
  EXPECT_EQ(restarts, 0);
}

TEST_F(PluginsTest, RestartAfterReinstallsWaitsForTheStreamToEnd) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  plugins::set_session_check_for_testing([] {
    return true;
  },
                                         10ms);
  std::atomic<bool> streaming = true;
  plugins::set_stream_check([&streaming]() {
    return streaming.load();
  });
  std::atomic<int> restarts = 0;
  plugins::set_restart_callback([&restarts]() {
    ++restarts;
  });

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("p", "succeeded");
  }));
  std::this_thread::sleep_for(200ms);
  EXPECT_EQ(restarts, 0);

  streaming = false;
  ASSERT_TRUE(eventually([&restarts] {
    return restarts > 0;
  }));
  EXPECT_EQ(restarts, 1);
}

TEST_F(PluginsTest, StoppingTheReinstallerWhileAStreamRunsSkipsTheRestart) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  plugins::set_stream_check([]() {
    return true;
  });
  std::atomic<int> restarts = 0;
  plugins::set_restart_callback([&restarts]() {
    ++restarts;
  });

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("p", "succeeded");
  }));
  plugins::load(paths());  // stops the reinstaller while it waits
  EXPECT_EQ(restarts, 0);
}

TEST(PluginsStatusTest, KeepsTheStatusAndFillsInEachNotice) {
  const auto node = json::parse(R"({
    "version": "1.2.3",
    "notices": [
      {"title": "Plain"},
      {"level": "warning", "title": "Outdated", "text": "Update it.", "href": "./plugins", "action": "Open"},
      {"title": "Docs", "href": "https://example.invalid/docs"}
    ]
  })");
  json status;
  std::string error;
  ASSERT_TRUE(plugins::parse_status(node, status, error)) << error;
  EXPECT_EQ(status["version"], "1.2.3");
  ASSERT_EQ(status["notices"].size(), 3);
  EXPECT_EQ(status["notices"][0], json::parse(R"({"level":"info","title":"Plain","text":"","href":"","action":""})"));
  EXPECT_EQ(status["notices"][1], json::parse(R"({"level":"warning","title":"Outdated","text":"Update it.","href":"./plugins","action":"Open"})"));
  EXPECT_EQ(status["notices"][2]["href"], "https://example.invalid/docs");

  ASSERT_TRUE(plugins::parse_status(json::object(), status, error)) << error;
  EXPECT_EQ(status["notices"], json::array());
}

/**
 * @brief A status a status script may not report.
 */
struct invalid_status_t {
  std::string name;  ///< Test name suffix.
  json status;  ///< Status the script wrote.
  std::string error;  ///< Text the error must contain.
};

/**
 * @brief Test fixture for each rejected status.
 */
class PluginsInvalidStatusTest: public testing::TestWithParam<invalid_status_t> {};

TEST_P(PluginsInvalidStatusTest, IsRejected) {
  json status;
  std::string error;
  EXPECT_FALSE(plugins::parse_status(GetParam().status, status, error));
  EXPECT_TRUE(error.contains(GetParam().error)) << error;
}

INSTANTIATE_TEST_SUITE_P(
  Plugins,
  PluginsInvalidStatusTest,
  testing::Values(
    invalid_status_t {"NotObject", json::array(), "the status must be an object"},
    invalid_status_t {"NoticesNotArray", {{"notices", "x"}}, "'notices' must be an array"},
    invalid_status_t {"TooManyNotices", {{"notices", json(plugins::MAX_NOTICES + 1, {{"title", "t"}})}}, "at most 10 notices"},
    invalid_status_t {"NoticeNotObject", {{"notices", {"x"}}}, "each notice must be an object"},
    invalid_status_t {"TitleNotString", {{"notices", {{{"title", 1}}}}}, "'title' must be a string"},
    invalid_status_t {"NoTitle", {{"notices", {{{"text", "t"}}}}}, "'title' must be 1 to"},
    invalid_status_t {"LongTitle", {{"notices", {{{"title", std::string(plugins::MAX_NOTICE_TITLE_LENGTH + 1, 't')}}}}}, "'title' must be 1 to"},
    invalid_status_t {"LongText", {{"notices", {{{"title", "t"}, {"text", std::string(plugins::MAX_NOTICE_TEXT_LENGTH + 1, 't')}}}}}, "'text' must be at most"},
    invalid_status_t {"BadLevel", {{"notices", {{{"title", "t"}, {"level", "danger"}}}}}, "'level' must be 'info' or 'warning'"},
    invalid_status_t {"ScriptLink", {{"notices", {{{"title", "t"}, {"href", "javascript:alert(1)"}}}}}, "'href' must start with ./ or https://"},
    invalid_status_t {"PlainHttpLink", {{"notices", {{{"title", "t"}, {"href", "http://example.invalid"}}}}}, "'href' must start with ./ or https://"},
    invalid_status_t {"LongLink", {{"notices", {{{"title", "t"}, {"href", "./" + std::string(plugins::MAX_NOTICE_HREF_LENGTH, 'p')}}}}}, "'href' must start with ./ or https://"},
    invalid_status_t {"LongAction", {{"notices", {{{"title", "t"}, {"action", std::string(plugins::MAX_NOTICE_ACTION_LENGTH + 1, 'a')}}}}}, "'action' must be at most"}
  ),
  [](const testing::TestParamInfo<invalid_status_t> &info) {
    return info.param.name;
  }
);

/**
 * @brief Test fixture with installed plugins that have status scripts.
 */
class PluginsStatusScriptTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    for (const auto *id : {"a", "b"}) {
      write_plugin(builtin_dir, id, {{"id", id}, {"name", std::format("Plugin {}", id)}, {"scripts", {{"status", "status.ps1"}}}});
    }
    write_plugin(builtin_dir, "plain", {{"id", "plain"}});
    write_text(state_file, R"({"plugins":{
      "a":{"installed":true,"active":true},
      "b":{"installed":true,"active":true},
      "plain":{"installed":true,"active":true}
    }})");
    plugins::load(paths());
  }

  /**
   * @brief Make the script runner write a status for each plugin, then exit.
   *
   * @param statuses Text each plugin's script writes, keyed by plugin ID; a plugin without one writes nothing.
   * @param exit_code Exit code the scripts return.
   */
  void scripts_write(std::map<std::string, std::string> statuses, int exit_code = 0) {
    plugins::set_script_runner_for_testing([this, statuses, exit_code](const std::string &command, bool elevated, const std::map<std::string, std::string> &env, const fs::path &working_dir, const fs::path &log_file, std::stop_token) {
      {
        std::scoped_lock lock {calls_mutex};
        calls.push_back({command, elevated, env, working_dir, log_file});
      }
      if (const auto it = statuses.find(env.at("SUNSHINE_PLUGIN_ID")); it != statuses.end()) {
        write_text(fs::path(env.at("SUNSHINE_PLUGIN_STATUS_FILE")), it->second);
      }
      return exit_code;
    });
  }
};

TEST_F(PluginsStatusScriptTest, RunsTheStatusScriptAsTheUser) {
  scripts_write({{"a", "\xEF\xBB\xBF" R"({"driver":"1.0","notices":[{"title":"Hello"}]})"}});
  json status;
  std::string error;
  ASSERT_EQ(plugins::plugin_status("a", status, error), plugins::result_e::ok) << error;
  EXPECT_EQ(status["driver"], "1.0");
  EXPECT_EQ(status["notices"][0]["title"], "Hello");

  ASSERT_EQ(calls.size(), 1);
  const auto &call = calls[0];
  EXPECT_EQ(call.command, plugins::script_command(builtin_dir / "a" / "status.ps1"));
  EXPECT_FALSE(call.elevated);
  EXPECT_EQ(call.working_dir, data_dir / "a");
  EXPECT_EQ(call.log_file, data_dir / "a" / ".status.log");
  const auto file = fs::path(call.env.at("SUNSHINE_PLUGIN_STATUS_FILE"));
  EXPECT_EQ(file.parent_path(), data_dir / "a");
  EXPECT_FALSE(fs::exists(file));
  EXPECT_TRUE(read_text(call.log_file).contains("Reporting the status"));
}

TEST_F(PluginsStatusScriptTest, RejectsRequestsItCannotRun) {
  json status;
  std::string error;
  EXPECT_EQ(plugins::plugin_status("missing", status, error), plugins::result_e::not_found);
  EXPECT_EQ(plugins::plugin_status("plain", status, error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains("has no status script")) << error;

  std::string uninstall_error;
  ASSERT_EQ(plugins::start_task("b", plugins::action_e::uninstall, uninstall_error), plugins::result_e::ok) << uninstall_error;
  plugins::wait_for_task();
  EXPECT_EQ(plugins::plugin_status("b", status, error), plugins::result_e::not_installed);

  plugins::set_session_check_for_testing([] {
    return false;
  },
                                         1ms);
  EXPECT_EQ(plugins::plugin_status("a", status, error), plugins::result_e::unavailable);
  EXPECT_TRUE(plugins::plugin_notices().empty());
}

/**
 * @brief A status script run that gives no status.
 */
struct failed_status_run_t {
  std::string name;  ///< Test name suffix.
  std::optional<std::string> content;  ///< Text the script writes, or `std::nullopt` for nothing.
  int exit_code;  ///< Exit code of the script.
  std::string error;  ///< Text the error must contain.
};

/**
 * @brief Test fixture for each failed status script run.
 */
class PluginsFailedStatusTest: public PluginsStatusScriptTest, public testing::WithParamInterface<failed_status_run_t> {};

TEST_P(PluginsFailedStatusTest, ReportsTheReason) {
  const auto &run = GetParam();
  std::map<std::string, std::string> statuses;
  if (run.content) {
    statuses["a"] = *run.content;
  }
  scripts_write(statuses, run.exit_code);
  json status;
  std::string error;
  EXPECT_EQ(plugins::plugin_status("a", status, error), plugins::result_e::invalid);
  EXPECT_TRUE(error.contains(run.error)) << error;
}

INSTANTIATE_TEST_SUITE_P(
  Plugins,
  PluginsFailedStatusTest,
  testing::Values(
    failed_status_run_t {"ExitCode", "{}", 3, "the status script failed with exit code 3"},
    failed_status_run_t {"NoFile", std::nullopt, 0, "the status script wrote no status"},
    failed_status_run_t {"InvalidJson", "{", 0, "the status script wrote invalid JSON"},
    failed_status_run_t {"BadStatus", "[]", 0, "the status script wrote a bad status: the status must be an object"},
    failed_status_run_t {"TooLarge", std::string(plugins::MAX_STATUS_FILE_SIZE + 1, ' '), 0, "wrote more than"}
  ),
  [](const testing::TestParamInfo<failed_status_run_t> &info) {
    return info.param.name;
  }
);

TEST_F(PluginsStatusScriptTest, NoticesComeFromEveryActivePluginInOrder) {
  scripts_write({
    {"a", R"({"notices":[{"title":"From a","level":"warning"}]})"},
    {"b", R"({"notices":[{"title":"First from b"},{"title":"Second from b"}]})"},
  });
  auto notices = plugins::plugin_notices();
  ASSERT_EQ(notices.size(), 3);
  EXPECT_EQ(notices[0]["plugin"], "a");
  EXPECT_EQ(notices[0]["plugin_name"], "Plugin a");
  EXPECT_EQ(notices[0]["level"], "warning");
  EXPECT_EQ(notices[1]["title"], "First from b");
  EXPECT_EQ(notices[2]["plugin"], "b");
  EXPECT_EQ(calls.size(), 2);  // The plugin without a status script runs nothing

  // A failing script adds nothing, and an inactive plugin isn't asked
  scripts_write({{"b", R"({"notices":[{"title":"From b"}]})"}});
  notices = plugins::plugin_notices();
  ASSERT_EQ(notices.size(), 1);
  EXPECT_EQ(notices[0]["plugin"], "b");

  std::string error;
  ASSERT_EQ(plugins::configure("b", false, std::nullopt, error), plugins::result_e::ok) << error;
  calls.clear();
  EXPECT_TRUE(plugins::plugin_notices().empty());
  EXPECT_EQ(calls.size(), 1);
}

TEST_F(PluginsTest, DefaultActivePluginsAreInstalledOnceAtStartup) {
  auto manifest = full_manifest("default");
  manifest.erase("idle_only");
  const auto dir = write_plugin(builtin_dir, "default", manifest);
  auto custom = full_manifest("custom");
  write_plugin(custom_dir, "custom", custom);
  auto off = full_manifest("off");
  off.erase("default_active");
  write_plugin(builtin_dir, "off", off);
  plugins::load(paths());

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("default", "succeeded");
  }));
  plugins::cancel_task();

  ASSERT_EQ(calls.size(), 1);  // Custom plugins and ones that aren't on by default stay as they are
  EXPECT_EQ(calls[0].command, plugins::script_command(dir / "install.ps1"));
  auto list = plugins::list();
  EXPECT_EQ(find_plugin(list, "default")["installed"], true);
  EXPECT_EQ(find_plugin(list, "default")["active"], true);
  EXPECT_EQ(find_plugin(list, "custom")["installed"], false);
  EXPECT_EQ(find_plugin(list, "off")["installed"], false);
  EXPECT_TRUE(plugins::load_state(state_file).at("default").installed_before);

  // Once the user uninstalls it, it stays uninstalled
  std::string error;
  ASSERT_EQ(plugins::start_task("default", plugins::action_e::uninstall, error), plugins::result_e::ok) << error;
  plugins::wait_for_task();
  plugins::load(paths());
  calls.clear();
  plugins::reinstall_updated_builtins();
  std::this_thread::sleep_for(200ms);
  plugins::cancel_task();
  EXPECT_TRUE(calls.empty());
  EXPECT_EQ(find_plugin(plugins::list(), "default")["installed"], false);
}

TEST_F(PluginsTest, AFailedDefaultInstallIsTriedOnce) {
  auto manifest = full_manifest("default");
  manifest.erase("idle_only");
  write_plugin(builtin_dir, "default", manifest);
  plugins::load(paths());
  runner_exit_code = 1;

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("default", "failed");
  }));
  plugins::cancel_task();
  EXPECT_EQ(calls.size(), 1);
  EXPECT_EQ(find_plugin(plugins::list(), "default")["installed"], false);

  // Not tried again at the next start; the user can install it from the web UI
  plugins::load(paths());
  calls.clear();
  plugins::reinstall_updated_builtins();
  std::this_thread::sleep_for(200ms);
  plugins::cancel_task();
  EXPECT_TRUE(calls.empty());
}

TEST_F(PluginsTest, StateRemembersPluginsThatWereInstalledBefore) {
  write_text(state_file, R"({"plugins":{
    "installed":{"installed":true},
    "removed":{"installed":false,"installed_before":true},
    "never":{"installed":false}
  }})");
  auto state = plugins::load_state(state_file);
  EXPECT_TRUE(state.at("installed").installed_before);  // Installed before this was recorded
  EXPECT_TRUE(state.at("removed").installed_before);
  EXPECT_FALSE(state.at("never").installed_before);

  ASSERT_TRUE(plugins::save_state(state_file, state));
  state = plugins::load_state(state_file);
  EXPECT_TRUE(state.at("removed").installed_before);
  EXPECT_FALSE(state.at("never").installed_before);
}

TEST_F(PluginsTest, AFailedStartupReinstallIsTriedOnce) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  runner_exit_code = 1;

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("p", "failed");
  }));
  // Long enough for another attempt if there were one
  std::this_thread::sleep_for(300ms);
  plugins::cancel_task();

  EXPECT_EQ(calls.size(), 1);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["needs_reinstall"], true);
  EXPECT_TRUE(plugins::prep_cmds({}).empty());
}

TEST_F(PluginsTest, StartupReinstallsWaitForASignedInUser) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  std::atomic<int> checks = 0;
  plugins::set_session_check_for_testing([&checks]() {
    return ++checks >= 3;
  },
                                         1ms);

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([] {
    return task_is("p", "succeeded");
  }));
  plugins::cancel_task();
  plugins::reset_session_check_for_testing();

  EXPECT_EQ(checks, 3);
  EXPECT_EQ(calls.size(), 1);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["needs_reinstall"], false);
}

TEST_F(PluginsTest, StartupReinstallsStopWhileWaitingForASignedInUser) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  std::atomic<int> checks = 0;
  plugins::set_session_check_for_testing([&checks]() {
    ++checks;
    return false;
  },
                                         1h);

  plugins::reinstall_updated_builtins();
  ASSERT_TRUE(eventually([&checks] {
    return checks > 0;
  }));
  const auto start = std::chrono::steady_clock::now();
  plugins::cancel_task();
  plugins::reset_session_check_for_testing();

  EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
  EXPECT_TRUE(calls.empty());
  EXPECT_EQ(find_plugin(plugins::list(), "p")["needs_reinstall"], true);
}

TEST_F(PluginsTest, StartupReinstallsDontWaitForAUserWhenNothingChanged) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"installed_version":"2.0.0"}}})");
  plugins::load(paths());
  std::atomic<int> checks = 0;
  plugins::set_session_check_for_testing([&checks]() {
    ++checks;
    return true;
  },
                                         1ms);

  plugins::reinstall_updated_builtins();
  // Starting again replaces the first thread
  plugins::reinstall_updated_builtins();
  plugins::cancel_task();
  plugins::reset_session_check_for_testing();

  EXPECT_EQ(checks, 0);
  EXPECT_TRUE(calls.empty());
}

TEST_F(PluginsTest, StartupReinstallsWaitForARunningOperation) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_plugin(builtin_dir, "other", full_manifest("other"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());

  std::promise<void> release;
  auto released = release.get_future().share();
  std::atomic<int> runs = 0;
  plugins::set_script_runner_for_testing([released, &runs](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &, std::stop_token) {
    if (++runs == 1) {
      released.wait();
    }
    return 0;
  });
  std::string error;
  ASSERT_EQ(plugins::start_task("other", plugins::action_e::install, error), plugins::result_e::ok) << error;

  plugins::reinstall_updated_builtins();
  std::this_thread::sleep_for(300ms);
  EXPECT_EQ(runs, 1);
  EXPECT_EQ(find_plugin(plugins::list(), "p")["needs_reinstall"], true);

  release.set_value();
  ASSERT_TRUE(eventually([] {
    return task_is("p", "succeeded");
  }));
  plugins::cancel_task();
  EXPECT_EQ(runs, 2);
}

TEST_F(PluginsTest, LoadStopsStartupReinstalls) {
  write_plugin(builtin_dir, "p", versioned_manifest("p", "2.0.0"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"installed_version":"1.0.0"}}})");
  plugins::load(paths());
  plugins::set_session_check_for_testing([] {
    return false;
  },
                                         1h);

  plugins::reinstall_updated_builtins();
  plugins::load(paths());
  plugins::reset_session_check_for_testing();
  EXPECT_TRUE(calls.empty());
}

namespace {
  /**
   * @brief A manifest whose `mode` option runs the apply script and whose `name` option is set for the host only.
   *
   * @param id Plugin ID.
   * @return Manifest JSON.
   */
  json override_manifest(const std::string &id) {
    auto manifest = apply_manifest(id);
    manifest["options"][2]["scope"] = "host";
    return manifest;
  }

#ifdef _WIN32
  /**
   * @brief Build a command that prints a label and the plugin's `multiplier` option.
   *
   * @param label Text printed before the value.
   * @return Command line.
   */
  std::string echo_multiplier(std::string_view label) {
    return std::format("cmd /c echo {}=%SUNSHINE_PLUGIN_OPT_MULTIPLIER%", label);
  }
#else
  /**
   * @brief Build a command that prints a label and the plugin's `multiplier` option.
   *
   * @param label Text printed before the value.
   * @return Command line.
   */
  std::string echo_multiplier(std::string_view label) {
    return std::format("sh -c \"echo {}=$SUNSHINE_PLUGIN_OPT_MULTIPLIER\"", label);
  }
#endif
}  // namespace

TEST_F(PluginsTest, AnOptionCanBeSetForTheHostOnly) {
  const auto dir = write_plugin(builtin_dir, "p", override_manifest("p"));
  std::string error;
  auto manifest = plugins::parse_manifest(override_manifest("p"), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_TRUE(plugins::is_overridable(manifest->options[0]));
  EXPECT_TRUE(manifest->options[2].host);
  EXPECT_FALSE(plugins::is_overridable(manifest->options[2]));  // host only
  EXPECT_FALSE(plugins::is_overridable(manifest->options[3]));  // runs the apply script

  auto stream = full_manifest("p");
  stream["options"][0]["scope"] = "stream";
  manifest = plugins::parse_manifest(stream, dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_FALSE(manifest->options[0].host);

  for (const json &scope : {json("everywhere"), json(true)}) {
    auto bad = full_manifest("p");
    bad["options"][0]["scope"] = scope;
    EXPECT_FALSE(plugins::parse_manifest(bad, dir, true, error));
    EXPECT_EQ(error, R"(option 'enabled': 'scope' must be "host" or "stream")");
  }
}

TEST_F(PluginsTest, OverridesKeepOnlyTheValuesTheySet) {
  const auto dir = write_plugin(builtin_dir, "p", override_manifest("p"));
  std::string error;
  const auto manifest = plugins::parse_manifest(override_manifest("p"), dir, true, error);
  ASSERT_TRUE(manifest) << error;

  auto result = plugins::normalize_overrides(*manifest, json::parse(R"({"multiplier":4,"enabled":false})"), true, error);
  ASSERT_TRUE(result) << error;
  EXPECT_EQ(*result, json::parse(R"({"multiplier":4,"enabled":false})"));

  EXPECT_EQ(*plugins::normalize_overrides(*manifest, nullptr, true, error), json::object());

  const std::vector<std::pair<std::string, std::string>> rejected {
    {R"({"missing":1})", "plugin 'p' has no option 'missing'"},
    {R"({"name":"Mine"})", "option 'name' of plugin 'p' can't be overridden"},
    {R"({"mode":"on"})", "option 'mode' of plugin 'p' can't be overridden"},
    {R"({"multiplier":99})", "invalid value for option 'multiplier'"},
    {R"([1])", "options must be an object"},
  };
  for (const auto &[input, expected] : rejected) {
    EXPECT_FALSE(plugins::normalize_overrides(*manifest, json::parse(input), true, error)) << input;
    EXPECT_EQ(error, expected);
  }

  // Leniently, what can't be used is dropped
  result = plugins::normalize_overrides(*manifest, json::parse(R"({"missing":1,"name":"Mine","mode":"on","multiplier":99,"enabled":false})"), false, error);
  EXPECT_EQ(*result, json::parse(R"({"enabled":false})"));
  EXPECT_EQ(*plugins::normalize_overrides(*manifest, json::array(), false, error), json::object());
}

TEST_F(PluginsTest, TheClientOverridesTheAppWhichOverridesThePlugin) {
  const auto dir = write_plugin(builtin_dir, "p", override_manifest("p"));
  std::string error;
  const auto manifest = plugins::parse_manifest(override_manifest("p"), dir, true, error);
  ASSERT_TRUE(manifest) << error;

  const auto plugin = json::parse(R"({"multiplier":3,"name":"Plugin","mode":"on"})");
  EXPECT_EQ(plugins::resolve_options(*manifest, plugin, nullptr, nullptr), json::parse(R"({"enabled":true,"multiplier":3,"name":"Plugin","mode":"on"})"));

  const auto app = json::parse(R"({"multiplier":5,"enabled":false,"name":"App","mode":"off"})");
  EXPECT_EQ(plugins::resolve_options(*manifest, plugin, app, nullptr), json::parse(R"({"enabled":false,"multiplier":5,"name":"Plugin","mode":"on"})"));

  const auto client = json::parse(R"({"multiplier":7,"bogus":1})");
  EXPECT_EQ(plugins::resolve_options(*manifest, plugin, app, client), json::parse(R"({"enabled":false,"multiplier":7,"name":"Plugin","mode":"on"})"));
  EXPECT_EQ(plugins::resolve_options(*manifest, plugin, nullptr, client), json::parse(R"({"enabled":true,"multiplier":7,"name":"Plugin","mode":"on"})"));
}

TEST_F(PluginsTest, ClientOverridesAreSavedAndForgotten) {
  write_plugin(builtin_dir, "p", override_manifest("p"));
  write_plugin(builtin_dir, "q", full_manifest("q"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"options":{"multiplier":3}}}})");
  plugins::load(paths());

  std::string error;
  ASSERT_EQ(plugins::set_client_overrides("tv", json::parse(R"({"p":{"options":{"multiplier":6}},"q":{"active":false,"options":{}}})"), error), plugins::result_e::ok) << error;
  ASSERT_EQ(plugins::set_client_overrides("phone", json::parse(R"({"p":{"active":true,"options":{"enabled":false}}})"), error), plugins::result_e::ok) << error;
  EXPECT_EQ(plugins::client_overrides(), json::parse(R"({
    "tv":{"p":{"options":{"multiplier":6}},"q":{"active":false}},
    "phone":{"p":{"options":{"enabled":false}}}
  })"));

  // They're kept with the plugin's own state
  plugins::load(paths());
  EXPECT_EQ(plugins::client_overrides()["tv"]["q"], json::parse(R"({"active":false})"));
  EXPECT_EQ(find_plugin(plugins::list(), "p")["config"]["multiplier"], 3);

  // Replacing a client's overrides drops the plugins left out, and an entry with nothing in it
  ASSERT_EQ(plugins::set_client_overrides("tv", json::parse(R"({"p":{"active":true,"options":{}}})"), error), plugins::result_e::ok) << error;
  EXPECT_FALSE(plugins::client_overrides().contains("tv"));

  ASSERT_EQ(plugins::set_client_overrides("tv", json::parse(R"({"q":{"active":false}})"), error), plugins::result_e::ok) << error;
  plugins::forget_client("tv");
  EXPECT_EQ(plugins::client_overrides(), json::parse(R"({"phone":{"p":{"options":{"enabled":false}}}})"));
  plugins::forget_client("unknown");

  plugins::forget_client("");
  EXPECT_EQ(plugins::client_overrides(), json::object());
  plugins::load(paths());
  EXPECT_EQ(plugins::client_overrides(), json::object());
}

TEST_F(PluginsTest, BadClientOverridesChangeNothing) {
  write_plugin(builtin_dir, "p", override_manifest("p"));
  plugins::load(paths());

  std::string error;
  ASSERT_EQ(plugins::set_client_overrides("tv", json::parse(R"({"p":{"options":{"multiplier":6}}})"), error), plugins::result_e::ok) << error;

  EXPECT_EQ(plugins::set_client_overrides("", json::object(), error), plugins::result_e::invalid);
  EXPECT_EQ(error, "a client UUID is required");
  EXPECT_EQ(plugins::set_client_overrides("tv", json::array(), error), plugins::result_e::invalid);
  EXPECT_EQ(error, "'plugins' must be an object");
  EXPECT_EQ(plugins::set_client_overrides("tv", json::parse(R"({"missing":{}})"), error), plugins::result_e::not_found);
  EXPECT_EQ(error, "plugin 'missing' not found");

  const std::vector<std::pair<std::string, std::string>> rejected {
    {R"({"p":true})", "the overrides of plugin 'p' must be an object"},
    {R"({"p":{"active":"no"}})", "'active' of plugin 'p' must be a boolean"},
    {R"({"p":{"options":{"name":"Mine"}}})", "option 'name' of plugin 'p' can't be overridden"},
  };
  for (const auto &[input, expected] : rejected) {
    EXPECT_EQ(plugins::set_client_overrides("tv", json::parse(input), error), plugins::result_e::invalid) << input;
    EXPECT_EQ(error, expected);
  }
  EXPECT_EQ(plugins::client_overrides(), json::parse(R"({"tv":{"p":{"options":{"multiplier":6}}}})"));
}

TEST_F(PluginsTest, AppOverridesAreValidated) {
  write_plugin(builtin_dir, "p", override_manifest("p"));
  write_plugin(builtin_dir, "q", full_manifest("q"));
  plugins::load(paths());

  std::string error;
  const auto result = plugins::normalize_app_overrides(json::parse(R"({"p":{"multiplier":2},"q":{}})"), error);
  ASSERT_TRUE(result) << error;
  EXPECT_EQ(*result, json::parse(R"({"p":{"multiplier":2}})"));

  EXPECT_FALSE(plugins::normalize_app_overrides(json::array(), error));
  EXPECT_EQ(error, "'plugin-options' must be an object");
  EXPECT_FALSE(plugins::normalize_app_overrides(json::parse(R"({"missing":{}})"), error));
  EXPECT_EQ(error, "plugin 'missing' not found");
  EXPECT_FALSE(plugins::normalize_app_overrides(json::parse(R"({"p":{"mode":"on"}})"), error));
  EXPECT_EQ(error, "option 'mode' of plugin 'p' can't be overridden");
}

TEST_F(PluginsTest, StreamScriptsGetTheAppsAndTheClientsValues) {
  write_plugin(builtin_dir, "p", override_manifest("p"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"options":{"multiplier":3},"clients":{
    "tv":{"options":{"multiplier":7}},
    "phone":{"active":false},
    "broken":"not an object"
  }}}})");
  plugins::load(paths());

  const auto app = json::parse(R"({"p":{"multiplier":5}})");
  EXPECT_EQ(plugins::stream_env("p", nullptr, {})->at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "3");
  EXPECT_EQ(plugins::stream_env("p", app, {})->at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "5");
  EXPECT_EQ(plugins::stream_env("p", app, "tv")->at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "7");
  EXPECT_EQ(plugins::stream_env("p", app, "broken")->at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "5");
  EXPECT_EQ(plugins::stream_env("p", app, "unknown")->at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "5");
  EXPECT_EQ(plugins::stream_env("p", app, "tv")->at("SUNSHINE_PLUGIN_ID"), "p");
  EXPECT_FALSE(plugins::stream_env("p", app, "phone"));
  EXPECT_FALSE(plugins::stream_env("missing", app, "tv"));

  EXPECT_TRUE(plugins::disabled_for_client("p", "phone"));
  EXPECT_FALSE(plugins::disabled_for_client("p", "tv"));
  EXPECT_FALSE(plugins::disabled_for_client("p", ""));
  EXPECT_FALSE(plugins::disabled_for_client("missing", "phone"));

  // The commands of an app name their plugin and carry the app's values until a client is known
  const auto cmds = plugins::prep_cmds({}, app);
  ASSERT_EQ(cmds.size(), 1);
  EXPECT_EQ(cmds[0].plugin, "p");
  EXPECT_EQ(cmds[0].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "5");
  EXPECT_EQ(plugins::prep_cmds({})[0].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "3");

  const auto listed = find_plugin(plugins::list(), "p");
  EXPECT_EQ(listed["options"][0]["overridable"], true);
  EXPECT_EQ(listed["options"][2]["overridable"], false);
  EXPECT_EQ(listed["options"][3]["overridable"], false);
}

TEST_F(PluginsTest, AClientCanTurnOffThePluginThatSetsUpTheDisplay) {
  write_plugin(builtin_dir, "display", {{"id", "display"}, {"name", "Display"}, {"order", 10}, {"manages_display", true}});
  write_plugin(builtin_dir, "later", {{"id", "later"}, {"name", "Later"}, {"order", 20}, {"manages_display", true}});
  write_text(state_file, R"({"plugins":{
    "display":{"installed":true,"active":true,"clients":{"tv":{"active":false},"both":{"active":false}}},
    "later":{"installed":true,"active":true,"clients":{"both":{"active":false}}}
  }})");
  plugins::load(paths());

  EXPECT_EQ(plugins::display_plugin({}), "Display");
  EXPECT_EQ(plugins::display_plugin({}, "phone"), "Display");
  EXPECT_EQ(plugins::display_plugin({}, "tv"), "Later");
  EXPECT_EQ(plugins::display_plugin({}, "both"), "");

  const auto apps_file = root / "apps.json";
  write_text(apps_file, R"({"env":{},"apps":[{"name":"Default"},{"name":"Excluded","exclude-plugins":["display","later"]}]})");
  auto proc = proc::parse(apps_file.string());
  ASSERT_TRUE(proc);
  const auto &apps = proc->get_apps();
  EXPECT_EQ(proc->get_display_plugin(std::stoi(apps[0].id), "tv"), "Later");
  EXPECT_EQ(proc->get_display_plugin(std::stoi(apps[0].id), "both"), "");
  EXPECT_EQ(proc->get_display_plugin(std::stoi(apps[0].id), "phone"), "Display");
  EXPECT_EQ(proc->get_display_plugin(std::stoi(apps[1].id), "tv"), "");
}

TEST_F(PluginsTest, ClientCommandsUseTheAppsAndTheClientsValues) {
  auto manifest = override_manifest("p");
  manifest["client_commands"] = json::parse(R"([{"id": "run", "script": "do.ps1"}])");
  write_plugin(builtin_dir, "p", manifest);
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"clients":{
    "tv":{"options":{"multiplier":7}},
    "phone":{"active":false}
  }}}})");
  plugins::load(paths());

  const auto app = json::parse(R"({"p":{"multiplier":5}})");
  auto offered = plugins::offered_client_commands({}, {}, app, "tv");
  ASSERT_EQ(offered.size(), 1);
  EXPECT_EQ(offered[0].grouped.at(0).env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "7");

  offered = plugins::offered_client_commands({}, {}, app);
  EXPECT_EQ(offered.at(0).grouped.at(0).env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "5");

  EXPECT_TRUE(plugins::offered_client_commands({}, {}, app, "phone").empty());
}

TEST_F(PluginsTest, AppsReadTheirPluginOptions) {
  write_plugin(builtin_dir, "p", override_manifest("p"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"options":{"multiplier":3}}}})");
  plugins::load(paths());

  const auto apps_file = root / "apps.json";
  write_text(apps_file, R"({"env":{},"apps":[
    {"name":"Overriding","plugin-options":{"p":{"multiplier":5}}},
    {"name":"Plain"},
    {"name":"Broken","plugin-options":"not an object"}
  ]})");
  auto proc = proc::parse(apps_file.string());
  ASSERT_TRUE(proc);

  const auto &apps = proc->get_apps();
  ASSERT_EQ(apps.size(), 3);
  EXPECT_EQ(apps[0].plugin_options, json::parse(R"({"p":{"multiplier":5}})"));
  EXPECT_EQ(apps[0].prep_cmds.at(0).env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "5");
  EXPECT_EQ(apps[1].plugin_options, json::object());
  EXPECT_EQ(apps[1].prep_cmds.at(0).env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "3");
  EXPECT_EQ(apps[2].plugin_options, json::object());
}

TEST_F(PluginsTest, ResolvingCommandsLeavesOthersAloneAndSkipsTurnedOffPlugins) {
  write_plugin(builtin_dir, "p", override_manifest("p"));
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"clients":{
    "tv":{"options":{"multiplier":7}},
    "phone":{"active":false}
  }}}})");
  plugins::load(paths());

  std::vector<proc::cmd_t> cmds;
  cmds.emplace_back("plugin-do", "plugin-undo", false).plugin = "p";
  cmds.emplace_back("gone-do", "", false).plugin = "gone";
  cmds.emplace_back("other-do", "", false).env = {{"X", "1"}};

  auto resolved = proc::resolve_plugin_cmds(cmds, json::parse(R"({"p":{"multiplier":5}})"), "tv");
  ASSERT_EQ(resolved.size(), 2);
  EXPECT_EQ(resolved[0].do_cmd, "plugin-do");
  EXPECT_EQ(resolved[0].undo_cmd, "plugin-undo");
  EXPECT_EQ(resolved[0].env.at("SUNSHINE_PLUGIN_OPT_MULTIPLIER"), "7");
  EXPECT_EQ(resolved[1].do_cmd, "other-do");
  EXPECT_EQ(resolved[1].env, (std::map<std::string, std::string> {{"X", "1"}}));

  resolved = proc::resolve_plugin_cmds(cmds, nullptr, "phone");
  ASSERT_EQ(resolved.size(), 1);
  EXPECT_EQ(resolved[0].do_cmd, "other-do");
}

/**
 * @brief Launches an app whose plugin commands print the plugin's `multiplier` option.
 */
class PluginsLaunchTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    output_file = root / "output.log";
    write_plugin(builtin_dir, "p", override_manifest("p"));
    write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true,"options":{"multiplier":3},"clients":{
      "tv":{"options":{"multiplier":7}},
      "phone":{"active":false}
    }}}})");
    plugins::load(paths());

    proc::ctx_t ctx {};
    ctx.name = "Desktop";
    ctx.id = "1";
    ctx.output = output_file.string();
    ctx.plugin_options = json::parse(R"({"p":{"multiplier":5}})");
    ctx.prep_cmds.emplace_back(echo_multiplier("do"), echo_multiplier("undo"), false).plugin = "p";
    ctx.connect_cmds.emplace_back(echo_multiplier("connect"), echo_multiplier("disconnect"), false, proc::cmd_t::type_e::connect).plugin = "p";
    ctx.exit_timeout = std::chrono::seconds {1};
    std::vector<proc::ctx_t> apps;
    apps.emplace_back(std::move(ctx));
    process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));
  }

  void TearDown() override {
    process->terminate();
    process.reset();
    PluginsTest::TearDown();
  }

  /**
   * @brief Build a launch session for a client.
   *
   * @param uuid The client's UUID.
   * @return The launch session.
   */
  static std::shared_ptr<rtsp_stream::launch_session_t> session(const std::string &uuid) {
    auto session = std::make_shared<rtsp_stream::launch_session_t>();
    session->client_name = uuid;
    session->client_uuid = uuid;
    return session;
  }

  /**
   * @brief Read what the commands printed since the last call.
   *
   * @return One entry per printed line.
   */
  std::vector<std::string> take_output() {
    std::vector<std::string> lines;
    std::ifstream file(output_file, std::ios::binary);
    file.seekg(read_offset);
    for (std::string line; std::getline(file, line);) {
      boost::trim_right(line);
      if (!line.empty()) {
        lines.push_back(line);
      }
    }
    file.clear();
    file.seekg(0, std::ios::end);
    if (const auto end = file.tellg(); end >= 0) {
      read_offset = end;
    }
    return lines;
  }

  fs::path output_file;  ///< Where the app's commands print.
  std::streamoff read_offset {};  ///< How much of the output take_output() has returned.
  std::unique_ptr<proc::proc_t> process;  ///< The process manager under test.
};

TEST_F(PluginsLaunchTest, ScriptsRunWithTheLaunchingClientsValuesAndResumesResolveAgain) {
  ASSERT_EQ(0, process->execute(1, session("tv")));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"do=7"}));

  // A resume by another client runs the connect scripts with its values
  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"disconnect=7"}));
  process->connect(*session("laptop"));
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect=5"}));
  process->disconnect();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"disconnect=5"}));

  // A client that turned the plugin off doesn't run it
  process->connect(*session("phone"));
  process->disconnect();
  EXPECT_TRUE(take_output().empty());

  // Undo runs with the values Do ran with, even after the options change
  std::string error;
  ASSERT_EQ(plugins::set_client_overrides("tv", json::parse(R"({"p":{"options":{"multiplier":8}}})"), error), plugins::result_e::ok) << error;
  process->terminate();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"undo=7"}));
}

TEST_F(PluginsLaunchTest, OnlyTheFirstPluginThatSetsUpTheDisplayRuns) {
  auto display_manifest = [this](const std::string &id, int order) {
    auto manifest = override_manifest(id);
    manifest["manages_display"] = true;
    manifest["order"] = order;
    return manifest;
  };
  write_plugin(builtin_dir, "screen-a", display_manifest("screen-a", 1));
  write_plugin(builtin_dir, "screen-b", display_manifest("screen-b", 2));
  auto other = override_manifest("p");
  other["manages_display"] = false;
  write_plugin(builtin_dir, "p", other);
  write_text(state_file, R"({"plugins":{
    "p":{"installed":true,"active":true},
    "screen-a":{"installed":true,"active":true,"clients":{"phone":{"active":false}}},
    "screen-b":{"installed":true,"active":true}
  }})");
  plugins::load(paths());
  ASSERT_TRUE(plugins::manages_display("screen-a"));
  EXPECT_FALSE(plugins::manages_display("p"));
  EXPECT_FALSE(plugins::manages_display("missing"));

  proc::ctx_t ctx {};
  ctx.name = "Desktop";
  ctx.id = "1";
  ctx.output = output_file.string();
  ctx.prep_cmds.emplace_back(echo_multiplier("a-do"), echo_multiplier("a-undo"), false).plugin = "screen-a";
  ctx.prep_cmds.emplace_back(echo_multiplier("b-do"), echo_multiplier("b-undo"), false).plugin = "screen-b";
  ctx.prep_cmds.emplace_back(echo_multiplier("p-do"), echo_multiplier("p-undo"), false).plugin = "p";
  ctx.exit_timeout = std::chrono::seconds {1};
  std::vector<proc::ctx_t> apps;
  apps.emplace_back(std::move(ctx));
  process->terminate();
  process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));

  // Each printed line is "label=value"; only the labels matter here
  auto labels = [this]() {
    std::vector<std::string> result;
    for (const auto &line : take_output()) {
      result.push_back(line.substr(0, line.find('=')));
    }
    return result;
  };

  ASSERT_EQ(0, process->execute(1, session("tv")));
  process->terminate();
  EXPECT_EQ(labels(), (std::vector<std::string> {"a-do", "p-do", "p-undo", "a-undo"}));

  // A client that turned the first one off gets the next one
  fs::remove(output_file);
  read_offset = 0;
  ASSERT_EQ(0, process->execute(1, session("phone")));
  process->terminate();
  EXPECT_EQ(labels(), (std::vector<std::string> {"b-do", "p-do", "p-undo", "b-undo"}));
}

TEST_F(PluginsLaunchTest, PluginOutputGoesToThePluginLog) {
  const auto log = root / "p.log";
  proc::ctx_t ctx {};
  ctx.name = "Desktop";
  ctx.id = "1";
  ctx.output = output_file.string();
  auto &cmd = ctx.prep_cmds.emplace_back(echo_multiplier("do"), echo_multiplier("undo"), false);
  cmd.plugin = "p";
  cmd.log_file = log.string();
  auto &other = ctx.prep_cmds.emplace_back(echo_multiplier("other"), false);
  other.plugin = "p";
  other.log_file = (root / "missing" / "p.log").string();  // Can't be opened, so the app's output gets it
  ctx.exit_timeout = std::chrono::seconds {1};
  std::vector<proc::ctx_t> apps;
  apps.emplace_back(std::move(ctx));
  process->terminate();
  process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));

  // A log too big starts over
  write_text(log, std::string(1024 * 1024 + 1, 'x'));
  ASSERT_EQ(0, process->execute(1, session("tv")));
  process->terminate();

  const auto text = read_text(log);
  EXPECT_EQ(text.find('x'), std::string::npos);
  EXPECT_NE(text.find("Do Cmd for Desktop"), std::string::npos);
  EXPECT_NE(text.find("do=7"), std::string::npos);
  EXPECT_NE(text.find("Undo Cmd for Desktop"), std::string::npos);
  EXPECT_NE(text.find("undo=7"), std::string::npos);
  EXPECT_EQ(take_output(), (std::vector<std::string> {"other=7"}));

  // Otherwise it grows
  ASSERT_EQ(0, process->execute(1, session("tv")));
  process->terminate();
  const auto again = read_text(log);
  EXPECT_EQ(again.find(text), 0);
  EXPECT_GT(again.size(), text.size());
}

TEST_F(PluginsLaunchTest, AClientThatTurnedThePluginOffDoesNotRunIt) {
  ASSERT_EQ(0, process->execute(1, session("phone")));
  process->disconnect();
  process->connect(*session("tv"));
  process->terminate();
  EXPECT_EQ(take_output(), (std::vector<std::string> {"connect=7"}));
}

#ifdef _WIN32
  #define FAILING_COMMAND "cmd /c \"echo The display is busy & exit 1\""
#else
  #define FAILING_COMMAND "sh -c \"echo The display is busy; exit 1\""
#endif

TEST_F(PluginsLaunchTest, AFailedDoCommandIsReportedInsteadOfTheStop) {
  const auto log = root / "p.log";
  proc::ctx_t ctx {};
  ctx.name = "Desktop";
  ctx.id = "1";
  ctx.output = output_file.string();
  auto &cmd = ctx.prep_cmds.emplace_back(FAILING_COMMAND, "", false);
  cmd.plugin = "p";
  cmd.log_file = log.string();
  ctx.exit_timeout = std::chrono::seconds {1};
  std::vector<proc::ctx_t> apps;
  apps.emplace_back(std::move(ctx));
  process->terminate();
  process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  system_tray::reset_tray_data_for_testing();
#endif

  EXPECT_NE(0, process->execute(1, session("tv")));
  EXPECT_EQ(plugins::log_error_summary(log), "The display is busy");
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  const auto &tray = system_tray::tray_data_for_testing();
  EXPECT_STREQ(tray.notification_title, "Plugin p Plugin Failed");
  EXPECT_STREQ(tray.notification_text, "The display is busy");
  EXPECT_NE(tray.notification_cb, nullptr);
  system_tray::reset_tray_data_for_testing();
#endif
}

TEST_F(PluginsLaunchTest, AFailedUndoCommandIsReported) {
  proc::ctx_t ctx {};
  ctx.name = "Desktop";
  ctx.id = "1";
  ctx.output = output_file.string();
  ctx.prep_cmds.emplace_back(echo_multiplier("do"), FAILING_COMMAND, false).plugin = "p";
  ctx.exit_timeout = std::chrono::seconds {1};
  std::vector<proc::ctx_t> apps;
  apps.emplace_back(std::move(ctx));
  process->terminate();
  process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));

  ASSERT_EQ(0, process->execute(1, session("tv")));
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  system_tray::reset_tray_data_for_testing();
#endif
  process->terminate();
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  // Without a log there's no error to show, so the notification points to the log
  const auto &tray = system_tray::tray_data_for_testing();
  EXPECT_STREQ(tray.notification_title, "Plugin p Plugin Failed");
  EXPECT_STREQ(tray.notification_text, "Click here to see its log.");
  system_tray::reset_tray_data_for_testing();
#endif
}

TEST_F(PluginsLaunchTest, AFailedConnectCommandIsReportedRightAway) {
  proc::ctx_t ctx {};
  ctx.name = "Desktop";
  ctx.id = "1";
  ctx.output = output_file.string();
  ctx.connect_cmds.emplace_back(FAILING_COMMAND, "", false, proc::cmd_t::type_e::connect).plugin = "p";
  ctx.exit_timeout = std::chrono::seconds {1};
  std::vector<proc::ctx_t> apps;
  apps.emplace_back(std::move(ctx));
  process->terminate();
  process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));

  ASSERT_EQ(0, process->execute(1, session("tv")));
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  system_tray::reset_tray_data_for_testing();
#endif
  // The launching client is connected already, so a resume runs the connect commands
  process->disconnect();
  process->connect(*session("tv"));
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
  EXPECT_STREQ(system_tray::tray_data_for_testing().notification_title, "Plugin p Plugin Failed");
  system_tray::reset_tray_data_for_testing();
#endif
}

TEST(PluginsNotifyTest, CommandsThatAreNotFromAPluginAreNotReported) {
  EXPECT_FALSE(proc::notify_plugin_failure(proc::cmd_t {"do", "undo", false}));
}

/**
 * @brief Test fixture with installed plugins that add to session traces.
 */
class PluginsSessionTraceScriptTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    for (const auto *id : {"a", "inactive"}) {
      write_plugin(builtin_dir, id, {{"id", id}, {"scripts", {{"session_trace", "trace.ps1"}}}});
    }
    write_plugin(builtin_dir, "plain", {{"id", "plain"}});
    write_text(state_file, R"({"plugins":{
      "a":{"installed":true,"active":true},
      "inactive":{"installed":true,"active":false},
      "plain":{"installed":true,"active":true}
    }})");
    plugins::load(paths());
  }

  /**
   * @brief Make the script runner write a result and an attached file, then exit.
   *
   * @param result Text the script writes as its result, or nothing.
   * @param exit_code Exit code the script returns.
   */
  void scripts_write(std::optional<std::string> result, int exit_code = 0) {
    plugins::set_script_runner_for_testing([this, result, exit_code](const std::string &command, bool elevated, const std::map<std::string, std::string> &env, const fs::path &working_dir, const fs::path &log_file, std::stop_token) {
      {
        std::scoped_lock lock {calls_mutex};
        calls.push_back({command, elevated, env, working_dir, log_file});
      }
      write_text(fs::path(env.at("SUNSHINE_SESSION_TRACE_OUTPUT_DIR")) / "report.html", "<p>report</p>");
      if (result) {
        write_text(fs::path(env.at("SUNSHINE_PLUGIN_RESULT_FILE")), *result);
      }
      return exit_code;
    });
  }

  /**
   * @brief Run the scripts for a session, collecting their results.
   *
   * @return Each result, with the files its output folder held when it was reported.
   */
  std::vector<std::pair<plugins::session_trace_result_t, std::vector<std::string>>> run() {
    std::vector<std::pair<plugins::session_trace_result_t, std::vector<std::string>>> results;
    plugins::run_session_trace_scripts(fs::path("C:/traces/session"), "TRACE-ID", [&results](const plugins::session_trace_result_t &result) {
      std::vector<std::string> files;
      for (const auto &entry : fs::directory_iterator(result.output_dir)) {
        files.push_back(entry.path().filename().string());
      }
      results.emplace_back(result, files);
    });
    return results;
  }
};

TEST_F(PluginsSessionTraceScriptTest, RunsTheScriptOfEachActivePluginAsTheUser) {
  scripts_write(R"({"title":"Latency test","items":[]})");
  const auto results = run();

  ASSERT_EQ(results.size(), 1);
  EXPECT_EQ(results[0].first.id, "a");
  EXPECT_EQ(results[0].first.description["title"], "Latency test");
  EXPECT_EQ(results[0].second, std::vector<std::string> {"report.html"});
  // The output folder goes once its files were taken
  EXPECT_FALSE(fs::exists(results[0].first.output_dir));

  ASSERT_EQ(calls.size(), 1);
  const auto &call = calls[0];
  EXPECT_EQ(call.command, plugins::script_command(builtin_dir / "a" / "trace.ps1"));
  EXPECT_FALSE(call.elevated);
  EXPECT_EQ(call.env.at("SUNSHINE_SESSION_TRACE_ID"), "TRACE-ID");
  EXPECT_EQ(fs::path(call.env.at("SUNSHINE_SESSION_TRACE_DIR")), fs::path("C:/traces/session").make_preferred());
  EXPECT_EQ(call.working_dir, data_dir / "a" / "session-trace");
  EXPECT_EQ(fs::path(call.env.at("SUNSHINE_SESSION_TRACE_OUTPUT_DIR")), data_dir / "a" / "session-trace" / "output");
  EXPECT_EQ(fs::path(call.env.at("SUNSHINE_PLUGIN_RESULT_FILE")).parent_path(), data_dir / "a" / "session-trace");
  EXPECT_EQ(call.log_file, data_dir / "a" / "session-trace" / ".session_trace.log");
  EXPECT_TRUE(read_text(call.log_file).contains("Adding to session trace TRACE-ID"));
}

TEST_F(PluginsSessionTraceScriptTest, AddsNothingFromAScriptThatFails) {
  scripts_write(R"({"title":"x"})", 2);
  EXPECT_TRUE(run().empty());
  scripts_write(std::nullopt);
  EXPECT_TRUE(run().empty());
  scripts_write("[1,2]");
  EXPECT_TRUE(run().empty());
  scripts_write("{");
  EXPECT_TRUE(run().empty());
  EXPECT_FALSE(fs::exists(data_dir / "a" / "session-trace" / "output"));
}

TEST_F(PluginsSessionTraceScriptTest, RunsNothingWithoutASignedInUser) {
  scripts_write("{}");
  plugins::set_session_check_for_testing([] {
    return false;
  },
                                         1ms);
  EXPECT_TRUE(run().empty());
  EXPECT_TRUE(calls.empty());
}

TEST_F(PluginsSessionTraceScriptTest, ReadsTheScriptFromTheManifest) {
  std::string error;
  const auto manifest = plugins::parse_manifest({{"id", "x"}, {"scripts", {{"session_trace", "trace.ps1"}}}}, builtin_dir / "a", true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->scripts.session_trace, "trace.ps1");
  EXPECT_FALSE(plugins::parse_manifest({{"id", "x"}, {"scripts", {{"session_trace", 1}}}}, builtin_dir / "a", true, error));
  EXPECT_FALSE(plugins::parse_manifest({{"id", "x"}, {"scripts", {{"session_trace", "../trace.ps1"}}}}, builtin_dir / "a", true, error));
}

/**
 * @brief Test fixture with plugins that restore the displays, installed or not.
 */
class PluginsRestoreDisplaysTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    write_plugin(builtin_dir, "a", {{"id", "a"}, {"name", "Plugin A"}, {"order", 1}, {"scripts", {{"undo", "undo.ps1"}, {"restore_displays", "undo.ps1"}}}});
    write_plugin(builtin_dir, "inactive", {{"id", "inactive"}, {"order", 2}, {"elevated", true}, {"scripts", {{"restore_displays", "restore.ps1"}}}});
    write_plugin(builtin_dir, "uninstalled", {{"id", "uninstalled"}, {"scripts", {{"restore_displays", "restore.ps1"}}}});
    write_plugin(builtin_dir, "stale", {{"id", "stale"}, {"version", "2.0"}, {"scripts", {{"restore_displays", "restore.ps1"}}}});
    write_plugin(builtin_dir, "plain", {{"id", "plain"}});
    write_text(state_file, R"({"plugins":{
      "a":{"installed":true,"active":true},
      "inactive":{"installed":true,"active":false},
      "uninstalled":{"installed":false},
      "stale":{"installed":true,"active":true,"installed_version":"1.0"},
      "plain":{"installed":true,"active":true}
    }})");
    plugins::load(paths());
  }

  void TearDown() override {
    plugins::set_restore_displays_timeout_for_testing(plugins::RESTORE_DISPLAYS_TIMEOUT);
    PluginsTest::TearDown();
  }
};

TEST_F(PluginsRestoreDisplaysTest, RunsTheScriptOfEveryInstalledPluginLikeItsUndoScript) {
  const auto results = plugins::run_restore_display_scripts();

  ASSERT_EQ(results.size(), 2);
  EXPECT_EQ(results[0].id, "a");
  EXPECT_EQ(results[0].name, "Plugin A");
  EXPECT_TRUE(results[0].ok);
  EXPECT_TRUE(results[0].error.empty());
  // Inactive plugins can still have left the displays changed
  EXPECT_EQ(results[1].id, "inactive");
  EXPECT_TRUE(results[1].ok);

  ASSERT_EQ(calls.size(), 2);
  EXPECT_EQ(calls[0].command, plugins::script_command(builtin_dir / "a" / "undo.ps1"));
  EXPECT_FALSE(calls[0].elevated);
  EXPECT_EQ(calls[0].working_dir, data_dir / "a");
  EXPECT_EQ(calls[0].log_file, data_dir / "a.log");
  EXPECT_EQ(fs::path(calls[0].env.at("SUNSHINE_PLUGIN_DATA_DIR")), data_dir / "a");
  EXPECT_TRUE(read_text(calls[0].log_file).contains("Restoring the displays"));
  EXPECT_EQ(calls[1].command, plugins::script_command(builtin_dir / "inactive" / "restore.ps1"));
  EXPECT_TRUE(calls[1].elevated);
}

TEST_F(PluginsRestoreDisplaysTest, ReportsAScriptThatFails) {
  runner_exit_code = 4;
  const auto results = plugins::run_restore_display_scripts();

  ASSERT_EQ(results.size(), 2);
  EXPECT_FALSE(results[0].ok);
  EXPECT_EQ(results[0].error, "the restore displays script failed with exit code 4");
}

TEST_F(PluginsRestoreDisplaysTest, StopsAScriptThatRunsTooLong) {
  plugins::set_restore_displays_timeout_for_testing(50ms);
  plugins::set_script_runner_for_testing([](const std::string &, bool, const std::map<std::string, std::string> &, const fs::path &, const fs::path &, std::stop_token stop) {
    while (!stop.stop_requested()) {
      std::this_thread::sleep_for(5ms);
    }
    return -1;
  });
  const auto results = plugins::run_restore_display_scripts();

  ASSERT_EQ(results.size(), 2);
  EXPECT_FALSE(results[0].ok);
  EXPECT_EQ(results[0].error, "the restore displays script did not finish within 1 seconds");
}

TEST_F(PluginsRestoreDisplaysTest, RunsNothingWithoutASignedInUser) {
  plugins::set_session_check_for_testing([] {
    return false;
  },
                                         1ms);
  EXPECT_TRUE(plugins::run_restore_display_scripts().empty());
  EXPECT_TRUE(calls.empty());
}

TEST_F(PluginsRestoreDisplaysTest, ReadsTheScriptFromTheManifest) {
  std::string error;
  const auto manifest = plugins::parse_manifest({{"id", "x"}, {"scripts", {{"restore_displays", "restore.ps1"}}}}, builtin_dir / "inactive", true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->scripts.restore_displays, "restore.ps1");
  EXPECT_FALSE(plugins::parse_manifest({{"id", "x"}, {"scripts", {{"restore_displays", 1}}}}, builtin_dir / "inactive", true, error));
  EXPECT_FALSE(plugins::parse_manifest({{"id", "x"}, {"scripts", {{"restore_displays", "../restore.ps1"}}}}, builtin_dir / "inactive", true, error));
}

TEST_F(PluginsTest, LaunchArgsAreObjectsKeyedByPlugin) {
  std::string error;
  EXPECT_EQ(plugins::parse_launch_args("", error), json::object());
  EXPECT_EQ(plugins::parse_launch_args(R"({"missing":{"game":"x"}})", error), json::parse(R"({"missing":{"game":"x"}})"));
  EXPECT_TRUE(error.empty());

  EXPECT_FALSE(plugins::parse_launch_args("{", error));
  EXPECT_EQ(error, "Launch arguments must be a JSON object");
  EXPECT_FALSE(plugins::parse_launch_args("[]", error));
  EXPECT_FALSE(plugins::parse_launch_args(R"({"Not An ID":{}})", error));
  EXPECT_EQ(error, "Launch arguments must be keyed by plugin ID");
  EXPECT_FALSE(plugins::parse_launch_args(R"({"p":"x"})", error));
  EXPECT_EQ(error, "Launch arguments for 'p' must be an object");
  EXPECT_FALSE(plugins::parse_launch_args(std::string(plugins::MAX_LAUNCH_ARGS_SIZE + 1, ' '), error));
  EXPECT_EQ(error, "Launch arguments are longer than 8192 bytes");
}

TEST_F(PluginsTest, TheFirstPluginWithALaunchScriptAndArgsRunsInPlaceOfTheApp) {
  write_plugin(builtin_dir, "plain", {{"id", "plain"}, {"order", 1}, {"scripts", {{"do", "do.ps1"}}}});
  write_plugin(builtin_dir, "first", {{"id", "first"}, {"order", 2}, {"elevated", true}, {"scripts", {{"launch", "launch.ps1"}}}});
  write_plugin(builtin_dir, "second", {{"id", "second"}, {"order", 3}, {"launch_wait", 20}, {"scripts", {{"launch", "launch.ps1"}}}});
  write_plugin(builtin_dir, "off", {{"id", "off"}, {"order", 0}, {"scripts", {{"launch", "launch.ps1"}}}});
  write_text(state_file, R"({"plugins":{
    "plain":{"installed":true,"active":true},
    "first":{"installed":true,"active":true,"clients":{"phone":{"active":false}}},
    "second":{"installed":true,"active":true},
    "off":{"installed":true,"active":false}
  }})");
  plugins::load(paths());

  const auto args = json::parse(R"({"off":{},"plain":{},"first":{"game":"Pok\u00e9mon"},"second":{},"missing":{}})");
  EXPECT_EQ(plugins::launch_args_plugins(args, {}, ""), (std::vector<std::string> {"plain", "first", "second"}));
  EXPECT_EQ(plugins::launch_args_plugins(args, {"plain"}, "phone"), (std::vector<std::string> {"second"}));

  const auto launch = plugins::launch_command(args, {}, nullptr, "");
  ASSERT_TRUE(launch);
  const auto &cmd = launch->cmd;
  EXPECT_EQ(cmd.plugin, "first");
  EXPECT_TRUE(cmd.elevated);
  EXPECT_NE(cmd.do_cmd.find("launch.ps1"), std::string::npos);
  EXPECT_FALSE(cmd.log_file.empty());
  EXPECT_EQ(cmd.env.at("SUNSHINE_PLUGIN_ID"), "first");
  EXPECT_EQ(cmd.env.at("SUNSHINE_PLUGIN_LAUNCH_ARGS"), R"({"game":"Pok\u00e9mon"})");

  EXPECT_EQ(plugins::launch_command(args, {"first"}, nullptr, "")->cmd.plugin, "second");

  // Only a plugin with launch_wait gets a file to say it's ready with
  EXPECT_TRUE(launch->ready_file.empty());
  EXPECT_FALSE(cmd.env.contains("SUNSHINE_PLUGIN_READY_FILE"));
  const auto waits = plugins::launch_command(args, {"first"}, nullptr, "");
  EXPECT_EQ(waits->wait, 20s);
  EXPECT_EQ(waits->ready_file, data_dir / "second" / "launch" / "ready");
  EXPECT_FALSE(waits->cmd.env.at("SUNSHINE_PLUGIN_READY_FILE").empty());

  EXPECT_FALSE(plugins::launch_command(json::parse(R"({"plain":{}})"), {}, nullptr, ""));
  EXPECT_FALSE(plugins::launch_command(json::object(), {}, nullptr, ""));
  EXPECT_TRUE(plugins::launch_args_env(args, "unknown").empty());
}

TEST_F(PluginsTest, ALaunchScriptMakesAPluginPerStream) {
  const auto dir = write_plugin(builtin_dir, "p", {{"id", "p"}, {"scripts", {{"launch", "launch.ps1"}}}});
  std::string error;
  const auto manifest = plugins::parse_manifest(json::parse(R"({"id":"p","scripts":{"launch":"launch.ps1"}})"), dir, true, error);
  ASSERT_TRUE(manifest) << error;
  EXPECT_EQ(manifest->scripts.launch, "launch.ps1");
  EXPECT_TRUE(plugins::per_stream(*manifest));
}

#ifdef _WIN32
TEST_F(PluginsTest, TheAppEndsWhenTheLaunchScriptDoes) {
  const auto dir = write_plugin(builtin_dir, "p", {{"id", "p"}, {"scripts", {{"do", "do.ps1"}, {"undo", "undo.ps1"}, {"launch", "launch.ps1"}}}});
  const auto out = (root / "out.txt").string();
  for (const std::string name : {"do", "undo", "launch"}) {
    write_text(dir / (name + ".ps1"), "Add-Content -LiteralPath '" + out + "' -Value ('" + name + " ' + $env:SUNSHINE_PLUGIN_LAUNCH_ARGS)\n");
  }
  write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
  plugins::load(paths());

  proc::ctx_t ctx {};
  ctx.name = "Desktop";
  ctx.id = "1";
  ctx.output = "null";
  ctx.auto_detach = true;  // The script exits within seconds, which mustn't count as detaching
  ctx.prep_cmds = plugins::prep_cmds({});
  std::vector<proc::ctx_t> apps {ctx};
  proc::proc_t process {boost::this_process::environment(), std::move(apps)};

  auto session = std::make_shared<rtsp_stream::launch_session_t>();
  session->launch_args = json::parse(R"({"p":{"game":"x"}})");
  ASSERT_EQ(process.execute(1, session), 0);
  EXPECT_EQ(process.launch_args(), session->launch_args);
  EXPECT_EQ(process.launch_args_plugins(), std::vector<std::string> {"p"});

  for (int i = 0; i < 300 && process.running() != 0; ++i) {
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_EQ(process.running(), 0);
  EXPECT_TRUE(process.launch_args().empty());
  EXPECT_TRUE(process.launch_args_plugins().empty());

  std::ifstream file {out};
  std::vector<std::string> lines;
  for (std::string line; std::getline(file, line);) {
    lines.push_back(line);
  }
  EXPECT_EQ(lines, (std::vector<std::string> {R"(do {"game":"x"})", R"(launch {"game":"x"})", R"(undo {"game":"x"})"}));

  // Without arguments the app runs as usual, here the desktop, which doesn't end by itself
  session->launch_args = json::object();
  ASSERT_EQ(process.execute(1, session), 0);
  EXPECT_EQ(process.running(), 1);
  process.terminate();
}

TEST(PluginsGamesTest, ParseGamesReadsEntries) {
  const json list = json::parse(R"({"games":[
    {"id":"1","name":"One","categories":["A","B"],"favorite":true,"lastPlayed":1798221678,"path":"C:/secret"},
    {"id":"2","name":"Two"},
    {"id":"1","name":"Again"}
  ],"later":1})");
  json games;
  std::string error;
  ASSERT_TRUE(plugins::parse_games(list, games, error)) << error;
  EXPECT_EQ(games, json::parse(R"([
    {"id":"1","name":"One","categories":["A","B"],"favorite":true,"lastPlayed":1798221678},
    {"id":"2","name":"Two","categories":[],"favorite":false}
  ])"));
}

/**
 * @brief A list a games script wrote that should be rejected, and the error it should produce.
 */
struct invalid_games_t {
  const char *name;  ///< Stable parameter name.
  json list;  ///< The list.
  const char *expected_error;  ///< Text expected in the error.
};

/**
 * @brief Parameterized fixture for rejected lists of games.
 */
class InvalidGamesTest: public testing::TestWithParam<invalid_games_t> {};

TEST_P(InvalidGamesTest, IsRejected) {
  json games;
  std::string error;
  EXPECT_FALSE(plugins::parse_games(GetParam().list, games, error));
  EXPECT_TRUE(error.contains(GetParam().expected_error)) << error;
}

INSTANTIATE_TEST_SUITE_P(
  Lists,
  InvalidGamesTest,
  testing::Values(
    invalid_games_t {"NotObject", json::array(), "must be an object with a 'games' array"},
    invalid_games_t {"GamesNotArray", json::parse(R"({"games":{}})"), "must be an object with a 'games' array"},
    invalid_games_t {"TooMany", {{"games", json(std::vector<int>(plugins::MAX_GAMES + 1))}}, "more than 10000 games"},
    invalid_games_t {"EntryNotObject", json::parse(R"({"games":["1"]})"), "'id' and a 'name'"},
    invalid_games_t {"NoName", json::parse(R"({"games":[{"id":"1"}]})"), "'id' and a 'name'"},
    invalid_games_t {"IdNotString", json::parse(R"({"games":[{"id":1,"name":"a"}]})"), "'id' and a 'name'"},
    invalid_games_t {"ControlCharacter", json::parse(R"({"games":[{"id":"1","name":"a\nb"}]})"), "'id' and a 'name'"},
    invalid_games_t {"CategoriesNotArray", json::parse(R"({"games":[{"id":"1","name":"a","categories":"b"}]})"), "'categories' must be an array"},
    invalid_games_t {"EmptyCategory", json::parse(R"({"games":[{"id":"1","name":"a","categories":[""]}]})"), "'categories' must be an array"},
    invalid_games_t {"FavoriteNotBoolean", json::parse(R"({"games":[{"id":"1","name":"a","favorite":1}]})"), "'favorite' must be a boolean"},
    invalid_games_t {"LastPlayedNegative", json::parse(R"({"games":[{"id":"1","name":"a","lastPlayed":-1}]})"), "'lastPlayed' must be a whole number"}
  ),
  [](const testing::TestParamInfo<invalid_games_t> &info) {
    return std::string(info.param.name);
  }
);

/**
 * @brief Fixture with two plugins that list games, and one that is off.
 */
class PluginsListGamesTest: public PluginsTest {
protected:
  void SetUp() override {
    PluginsTest::SetUp();
    const json scripts {{"launch", "launch.ps1"}, {"games", "games.ps1"}};
    const json options = json::parse(R"([{"id":"mode","type":"string","label":"Mode","default":"a"}])");
    write_plugin(builtin_dir, "one", {{"id", "one"}, {"name", "One"}, {"order", 1}, {"scripts", scripts}, {"options", options}});
    write_plugin(builtin_dir, "two", {{"id", "two"}, {"name", "Two"}, {"order", 2}, {"scripts", scripts}});
    write_plugin(builtin_dir, "off", {{"id", "off"}, {"order", 3}, {"scripts", scripts}});
    write_plugin(builtin_dir, "none", {{"id", "none"}, {"order", 4}, {"scripts", {{"launch", "launch.ps1"}}}});
    write_text(state_file, R"({"plugins":{"one":{"installed":true,"active":true},"two":{"installed":true,"active":true},"off":{"installed":true,"active":false},"none":{"installed":true,"active":true}}})");
    plugins::load(paths());
    const auto session_check = [this] {
      return user_ready;
    };
    plugins::set_session_check_for_testing(session_check, 1ms);
    // Lists a game named after the plugin and how many times a script ran
    plugins::set_script_runner_for_testing([this](const std::string &command, bool elevated, const std::map<std::string, std::string> &env, const fs::path &working_dir, const fs::path &log_file, std::stop_token) {
      std::scoped_lock lock {calls_mutex};
      calls.push_back({command, elevated, env, working_dir, log_file});
      if (const auto &id = env.at("SUNSHINE_PLUGIN_ID"); id != failing) {
        write_text(fs::path(env.at("SUNSHINE_PLUGIN_GAMES_FILE")), content.empty() ? json {{"games", {{{"id", id}, {"name", std::to_string(calls.size())}}}}}.dump() : content);
      }
      return runner_exit_code;
    });
  }

  void TearDown() override {
    plugins::set_games_max_age_for_testing(plugins::GAMES_MAX_AGE);
    PluginsTest::TearDown();
  }

  /**
   * @brief List the games, checking that there's one answer.
   *
   * @param excluded Plugins the application opted out of.
   * @param app_overrides The application's plugin options.
   * @param client Client UUID.
   * @param refresh Whether to run the scripts even when a list is remembered.
   * @return The libraries.
   */
  static json list(const std::vector<std::string> &excluded = {}, const json &app_overrides = json::object(), const std::string &client = {}, bool refresh = false) {
    json answered;
    int answers = 0;
    plugins::list_games(excluded, app_overrides, client, refresh, [&](const json &libraries) {
      answered = libraries;
      ++answers;
    });
    EXPECT_EQ(answers, 1);
    return answered;
  }

  bool user_ready = true;  ///< Whether a user is signed in.
  std::string failing;  ///< ID of the plugin whose script writes no list.
  std::string content;  ///< What the scripts write instead of their list, or empty.
};

TEST_F(PluginsListGamesTest, ListsTheGamesOfEveryPluginThatIsOn) {
  const auto libraries = list();
  ASSERT_EQ(libraries.size(), 2);
  EXPECT_EQ(libraries[0]["plugin"], "one");
  EXPECT_EQ(libraries[0]["name"], "One");
  EXPECT_EQ(libraries[0]["status"], "ok");
  EXPECT_EQ(libraries[0]["stale"], false);
  EXPECT_EQ(libraries[0]["games"][0]["id"], "one");
  EXPECT_EQ(libraries[1]["plugin"], "two");

  ASSERT_EQ(calls.size(), 2);
  for (const auto &call : calls) {
    const auto dir = data_dir / call.env.at("SUNSHINE_PLUGIN_ID") / "games";
    EXPECT_FALSE(call.elevated);
    EXPECT_EQ(call.working_dir, dir);
    EXPECT_EQ(fs::path(call.env.at("SUNSHINE_PLUGIN_GAMES_FILE")).parent_path(), dir);
    EXPECT_FALSE(fs::exists(call.env.at("SUNSHINE_PLUGIN_GAMES_FILE")));
  }
}

TEST_F(PluginsListGamesTest, FollowsTheApplicationAndTheClient) {
  std::string error;
  ASSERT_EQ(plugins::set_client_overrides("tv", json::parse(R"({"two":{"active":false}})"), error), plugins::result_e::ok) << error;

  auto libraries = list({"one"});
  ASSERT_EQ(libraries.size(), 1);
  EXPECT_EQ(libraries[0]["plugin"], "two");
  EXPECT_TRUE(list({"one"}, json::object(), "tv").empty());

  // An application with an option of its own gets a list of its own
  calls.clear();
  list({"two"});
  libraries = list({"two"}, json::parse(R"({"one":{"mode":"b"}})"));
  ASSERT_EQ(calls.size(), 2);
  EXPECT_EQ(calls[0].env.at("SUNSHINE_PLUGIN_OPT_MODE"), "a");
  EXPECT_EQ(calls[1].env.at("SUNSHINE_PLUGIN_OPT_MODE"), "b");
  EXPECT_EQ(libraries[0]["games"][0]["name"], "2");
}

TEST_F(PluginsListGamesTest, RemembersTheListUntilItIsOldOrARefresh) {
  EXPECT_EQ(list({"two"})[0]["games"][0]["name"], "1");
  EXPECT_EQ(list({"two"})[0]["games"][0]["name"], "1");
  EXPECT_EQ(calls.size(), 1);

  const auto refreshed = list({"two"}, json::object(), {}, true);
  EXPECT_EQ(refreshed[0]["games"][0]["name"], "2");
  EXPECT_EQ(refreshed[0]["stale"], false);

  // An old list is answered with, then made again
  plugins::set_games_max_age_for_testing(0ms);
  const auto old = list({"two"});
  EXPECT_EQ(old[0]["games"][0]["name"], "2");
  EXPECT_EQ(old[0]["stale"], true);
  EXPECT_EQ(calls.size(), 3);
  plugins::set_games_max_age_for_testing(plugins::GAMES_MAX_AGE);
  EXPECT_EQ(list({"two"})[0]["games"][0]["name"], "3");

  plugins::load(paths());
  EXPECT_EQ(list({"two"})[0]["games"][0]["name"], "4");
}

TEST_F(PluginsListGamesTest, RequestsAtTheSameTimeShareARun) {
  std::atomic<bool> started {false};
  std::atomic<int> runs {0};
  plugins::set_script_runner_for_testing([&](const std::string &, bool, const std::map<std::string, std::string> &env, const fs::path &, const fs::path &, std::stop_token) {
    ++runs;
    started = true;
    std::this_thread::sleep_for(500ms);
    write_text(fs::path(env.at("SUNSHINE_PLUGIN_GAMES_FILE")), R"({"games":[{"id":"1","name":"Shared"}]})");
    return 0;
  });
  auto first = std::async(std::launch::async, [] {
    return list({"two"});
  });
  while (!started) {
    std::this_thread::sleep_for(1ms);
  }
  EXPECT_EQ(list({"two"})[0]["games"][0]["name"], "Shared");
  EXPECT_EQ(first.get()[0]["games"][0]["name"], "Shared");
  EXPECT_EQ(runs, 1);
}

TEST_F(PluginsListGamesTest, AFailedScriptKeepsTheLastList) {
  failing = "one";
  auto libraries = list();
  EXPECT_EQ(libraries[0]["status"], "failed");
  EXPECT_TRUE(libraries[0]["games"].empty());
  EXPECT_EQ(libraries[1]["status"], "ok");

  failing.clear();
  EXPECT_EQ(list()[0]["status"], "ok");

  for (const std::string bad : {"not json", "[]"}) {
    content = bad;
    libraries = list({}, json::object(), {}, true);
    EXPECT_EQ(libraries[0]["status"], "failed");
    EXPECT_EQ(libraries[0]["games"][0]["id"], "one");
  }
}

TEST_F(PluginsListGamesTest, NeedsASignedInUser) {
  user_ready = false;
  const auto libraries = list();
  ASSERT_EQ(libraries.size(), 2);
  EXPECT_EQ(libraries[0]["status"], "no_user");
  EXPECT_TRUE(libraries[0]["games"].empty());
  EXPECT_TRUE(calls.empty());
}

/**
 * @brief Launch an app in whose place a plugin's launch script runs.
 */
class PluginsLaunchWaitTest: public PluginsTest {
protected:
  /**
   * @brief Launch with a launch script the stream waits for.
   *
   * @param script PowerShell code of the script.
   * @param wait The manifest's `launch_wait`.
   * @return What proc_t::execute() returned.
   */
  int launch(const std::string &script, int wait) {
    const auto dir = write_plugin(builtin_dir, "p", {{"id", "p"}, {"launch_wait", wait}, {"scripts", {{"launch", "launch.ps1"}}}});
    write_text(dir / "launch.ps1", script);
    write_text(state_file, R"({"plugins":{"p":{"installed":true,"active":true}}})");
    // Left from an earlier launch
    write_text(data_dir / "p" / "launch" / "ready", "");
    plugins::load(paths());

    proc::ctx_t ctx {};
    ctx.name = "Desktop";
    ctx.id = "1";
    ctx.output = "null";
    ctx.exit_timeout = 5s;
    std::vector<proc::ctx_t> apps {ctx};
    process = std::make_unique<proc::proc_t>(boost::this_process::environment(), std::move(apps));
    auto session = std::make_shared<rtsp_stream::launch_session_t>();
    session->launch_args = json::parse(R"({"p":{}})");
    const auto started = std::chrono::steady_clock::now();
    const int result = process->execute(1, session);
    took = std::chrono::steady_clock::now() - started;
    return result;
  }

  void TearDown() override {
    if (process) {
      process->terminate();
    }
    PluginsTest::TearDown();
  }

  std::unique_ptr<proc::proc_t> process;  ///< The process manager under test.
  std::chrono::steady_clock::duration took {};  ///< How long the launch took.
};

TEST_F(PluginsLaunchWaitTest, WaitsUntilTheScriptIsReady) {
  ASSERT_EQ(launch("Start-Sleep -Seconds 2\nSet-Content -LiteralPath $env:SUNSHINE_PLUGIN_READY_FILE -Value ''\nStart-Sleep -Seconds 60\n", 40), 0);
  EXPECT_GE(took, 2s);
  EXPECT_LT(took, 35s);
  EXPECT_EQ(process->running(), 1);
}

TEST_F(PluginsLaunchWaitTest, TheScriptHasNoConsoleWindow) {
  ASSERT_EQ(launch("$k = Add-Type -PassThru -Name K -MemberDefinition '[DllImport(\"kernel32.dll\")] public static extern System.IntPtr GetConsoleWindow();'\n"
                   "Set-Content -LiteralPath (Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'window.txt') -Value ([long] $k::GetConsoleWindow())\n"
                   "Set-Content -LiteralPath $env:SUNSHINE_PLUGIN_READY_FILE -Value ''\nStart-Sleep -Seconds 60\n",
                   40),
            0);
  std::ifstream file {data_dir / "p" / "window.txt"};
  long long window = -1;
  file >> window;
  EXPECT_EQ(window, 0);

  // With no window to ask, quitting doesn't wait for the app's exit timeout
  const auto started = std::chrono::steady_clock::now();
  process->terminate();
  EXPECT_LT(std::chrono::steady_clock::now() - started, 4s);
}

TEST_F(PluginsLaunchWaitTest, StartsAnywayWhenTheScriptTakesTooLong) {
  ASSERT_EQ(launch("Start-Sleep -Seconds 60\n", 1), 0);
  EXPECT_GE(took, 1s);
  EXPECT_EQ(process->running(), 1);
}

TEST_F(PluginsLaunchWaitTest, FailsWhenTheScriptDoes) {
  EXPECT_EQ(launch("exit 3\n", 40), -1);
  EXPECT_LT(took, 35s);
  EXPECT_EQ(process->running(), 0);
}

TEST_F(PluginsLaunchWaitTest, AScriptThatIsAlreadyDoneIsNotAFailure) {
  EXPECT_EQ(launch("exit 0\n", 40), 0);
  EXPECT_LT(took, 35s);
}
#endif
