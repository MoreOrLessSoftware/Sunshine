/**
 * @file tests/unit/test_display_restore.cpp
 * @brief Test src/display_restore.* and turning on every display.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <atomic>
#include <future>
#include <string>
#include <vector>

// local includes
#include <src/display_device.h>
#include <src/display_restore.h>

#ifdef _WIN32
  // lib includes
  #include <display_device/windows/win_display_device_interface.h>
#endif

using namespace std::literals;

namespace {
  /**
   * @brief Steps that record the order they ran in and succeed unless told otherwise.
   */
  struct fake_steps_t {
    bool session = false;  ///< Whether a session is "running".
    bool reset_ok = true;  ///< What the settings step returns.
    bool displays_ok = true;  ///< What the displays step returns.
    std::vector<plugins::restore_result_t> plugin_results;  ///< What the plugin step returns.
    std::vector<std::string> order;  ///< The steps that ran.

    /**
     * @brief Return steps that act on this object.
     *
     * @return The steps.
     */
    display_restore::steps_t steps() {
      return {
        .session_running = [this] {
          return session;
        },
        .end_session = [this] {
          order.emplace_back("end_session");
        },
        .plugin_scripts = [this] {
          order.emplace_back("plugins");
          return plugin_results;
        },
        .reset_settings = [this] {
          order.emplace_back("settings");
          return reset_ok;
        },
        .turn_on_displays = [this] {
          order.emplace_back("displays");
          return displays_ok;
        },
      };
    }
  };
}  // namespace

TEST(DisplayRestoreTest, EndsTheSessionFirstAndTurnsTheDisplaysOnLast) {
  fake_steps_t fake;
  fake.session = true;
  fake.plugin_results = {{.id = "virtual-display", .name = "Virtual Display", .ok = true}};

  const auto steps = display_restore::run(fake.steps());

  EXPECT_EQ(fake.order, (std::vector<std::string> {"end_session", "plugins", "settings", "displays"}));
  ASSERT_EQ(steps.size(), 4);
  EXPECT_EQ(steps[0].kind, "session");
  EXPECT_EQ(steps[1].kind, "plugin");
  EXPECT_EQ(steps[1].name, "Virtual Display");
  EXPECT_EQ(steps[2].kind, "settings");
  EXPECT_EQ(steps[3].kind, "displays");
  for (const auto &step : steps) {
    EXPECT_TRUE(step.ok) << step.kind;
    EXPECT_TRUE(step.error.empty()) << step.kind;
  }
}

TEST(DisplayRestoreTest, RunsEveryStepWhenOneFails) {
  fake_steps_t fake;
  fake.reset_ok = false;
  fake.displays_ok = false;
  fake.plugin_results = {{.id = "p", .name = "P", .ok = false, .error = "the restore displays script failed with exit code 1"}};

  const auto steps = display_restore::run(fake.steps());

  // No session was running, so there's nothing to end
  EXPECT_EQ(fake.order, (std::vector<std::string> {"plugins", "settings", "displays"}));
  ASSERT_EQ(steps.size(), 3);
  EXPECT_FALSE(steps[0].ok);
  EXPECT_EQ(steps[0].error, "the restore displays script failed with exit code 1");
  EXPECT_FALSE(steps[1].ok);
  EXPECT_EQ(steps[1].error, "couldn't clear Sunshine's saved display settings");
  EXPECT_FALSE(steps[2].ok);
  EXPECT_EQ(steps[2].error, "couldn't turn on every connected display");
}

TEST(DisplayRestoreTest, StartsOneRestoreAtATimeAndReportsTheLatest) {
  std::promise<void> release;
  auto released = release.get_future().share();
  std::atomic_bool entered = false;
  fake_steps_t fake;
  fake.plugin_results = {{.id = "p", .name = "P", .ok = false, .error = "failed"}};
  auto steps = fake.steps();
  steps.plugin_scripts = [&released, &entered, &fake] {
    entered = true;
    released.wait();
    return fake.plugin_results;
  };
  display_restore::set_steps_for_testing(steps);

  const auto before = display_restore::status();
  EXPECT_FALSE(before["running"].get<bool>());
  EXPECT_TRUE(before["steps"].empty());

  ASSERT_TRUE(display_restore::start());
  while (!entered) {
    std::this_thread::sleep_for(1ms);
  }
  EXPECT_TRUE(display_restore::status()["running"].get<bool>());
  EXPECT_FALSE(display_restore::start());

  release.set_value();
  display_restore::wait_for_testing();
  const auto after = display_restore::status();
  EXPECT_FALSE(after["running"].get<bool>());
  ASSERT_EQ(after["steps"].size(), 3);
  EXPECT_EQ(after["steps"][0]["kind"], "plugin");
  EXPECT_EQ(after["steps"][0]["name"], "P");
  EXPECT_FALSE(after["steps"][0]["ok"].get<bool>());
  EXPECT_EQ(after["steps"][0]["error"], "failed");
  EXPECT_EQ(after["steps"][1], (nlohmann::json {{"kind", "settings"}, {"ok", true}}));

  // A finished restore doesn't stop the next one
  EXPECT_TRUE(display_restore::start());
  display_restore::reset_for_testing();
  EXPECT_TRUE(display_restore::status()["steps"].empty());
}

TEST(DisplayRestoreTest, DefaultStepsAreAllSet) {
  const auto steps = display_restore::default_steps();
  EXPECT_TRUE(steps.session_running);
  EXPECT_TRUE(steps.end_session);
  EXPECT_TRUE(steps.plugin_scripts);
  EXPECT_TRUE(steps.reset_settings);
  EXPECT_TRUE(steps.turn_on_displays);
  // Tests run without a session
  EXPECT_FALSE(steps.session_running());
}

#ifdef _WIN32
namespace {
  /**
   * @brief Display API with fixed devices and topology, recording the topology it is asked to set.
   */
  class fake_display_api_t: public display_device::WinDisplayDeviceInterface {
  public:
    bool access = true;  ///< What isApiAccessAvailable() returns.
    display_device::EnumeratedDeviceList devices;  ///< What enumAvailableDevices() returns.
    display_device::ActiveTopology topology;  ///< What getCurrentTopology() returns.
    bool valid = true;  ///< What isTopologyValid() returns.
    bool set_ok = true;  ///< What setTopology() returns.
    std::optional<display_device::ActiveTopology> set;  ///< The topology setTopology() was given.

    [[nodiscard]] bool isApiAccessAvailable() const override {
      return access;
    }

    [[nodiscard]] display_device::EnumeratedDeviceList enumAvailableDevices() const override {
      return devices;
    }

    [[nodiscard]] std::string getDisplayName(const std::string &) const override {
      return {};
    }

    [[nodiscard]] display_device::ActiveTopology getCurrentTopology() const override {
      return topology;
    }

    [[nodiscard]] bool isTopologyValid(const display_device::ActiveTopology &) const override {
      return valid;
    }

    [[nodiscard]] bool isTopologyTheSame(const display_device::ActiveTopology &lhs, const display_device::ActiveTopology &rhs) const override {
      return lhs == rhs;
    }

    [[nodiscard]] bool setTopology(const display_device::ActiveTopology &new_topology) override {
      set = new_topology;
      return set_ok;
    }

    [[nodiscard]] display_device::DeviceDisplayModeMap getCurrentDisplayModes(const display_device::StringSet &) const override {
      return {};
    }

    [[nodiscard]] bool setDisplayModes(const display_device::DeviceDisplayModeMap &) override {
      return false;
    }

    [[nodiscard]] bool isPrimary(const std::string &) const override {
      return false;
    }

    [[nodiscard]] bool setAsPrimary(const std::string &) override {
      return false;
    }

    [[nodiscard]] display_device::HdrStateMap getCurrentHdrStates(const display_device::StringSet &) const override {
      return {};
    }

    [[nodiscard]] bool setHdrStates(const display_device::HdrStateMap &) override {
      return false;
    }
  };

  /**
   * @brief Make a connected display.
   *
   * @param id Device ID.
   * @param friendly_name Name, or empty for a display without one.
   * @return The display.
   */
  display_device::EnumeratedDevice device(const std::string &id, const std::string &friendly_name = {}) {
    display_device::EnumeratedDevice device;
    device.m_device_id = id;
    device.m_display_name = "\\\\.\\" + id;
    device.m_friendly_name = friendly_name;
    return device;
  }
}  // namespace

TEST(TurnOnAllDisplaysTest, LeavesDisplaysThatAreAllOnAlone) {
  fake_display_api_t api;
  api.devices = {device("A"), device("B"), device("C")};
  api.topology = {{"A", "B"}, {"C"}};

  EXPECT_TRUE(display_device::turn_on_all_displays(api));
  EXPECT_FALSE(api.set);
}

TEST(TurnOnAllDisplaysTest, AddsEachDisplayThatIsOffNextToTheOthers) {
  fake_display_api_t api;
  api.devices = {device("A", "Monitor"), device("B"), device("C", "TV")};
  // A and C are duplicated, B is off
  api.topology = {{"A", "C"}};

  EXPECT_TRUE(display_device::turn_on_all_displays(api));
  ASSERT_TRUE(api.set);
  EXPECT_EQ(*api.set, (display_device::ActiveTopology {{"A", "C"}, {"B"}}));

  // With every display off, each is turned on by itself
  api.topology = {};
  api.set.reset();
  EXPECT_TRUE(display_device::turn_on_all_displays(api));
  EXPECT_EQ(*api.set, (display_device::ActiveTopology {{"A"}, {"B"}, {"C"}}));
}

TEST(TurnOnAllDisplaysTest, FailsWhenTheDisplaysCantBeTurnedOn) {
  fake_display_api_t api;
  api.devices = {device("A"), device("B")};
  api.topology = {{"A"}};

  api.valid = false;
  EXPECT_FALSE(display_device::turn_on_all_displays(api));
  EXPECT_FALSE(api.set);

  api.valid = true;
  api.set_ok = false;
  EXPECT_FALSE(display_device::turn_on_all_displays(api));
  EXPECT_TRUE(api.set);

  api.devices.clear();
  EXPECT_FALSE(display_device::turn_on_all_displays(api));

  api.access = false;
  EXPECT_FALSE(display_device::turn_on_all_displays(api));
}
#endif
