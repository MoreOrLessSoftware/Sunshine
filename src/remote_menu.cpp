/**
 * @file src/remote_menu.cpp
 * @brief Definitions for working a client's overlay menu from gamepads connected to the host.
 */
// standard includes
#include <algorithm>
#include <limits>
#include <map>
#include <mutex>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "logging.h"
#include "remote_menu.h"

using namespace std::literals;

namespace remote_menu {
  namespace {
    /**
     * @brief A session whose client takes overlay menu input.
     */
    struct session_entry_t {
      const void *session;  ///< The session's key.
      queue_t queue;  ///< Where its messages go.
      bool open;  ///< Whether its menu is open.
    };

    std::mutex mutex;  ///< Guards everything below.
    std::vector<session_entry_t> sessions;  ///< Oldest first; the last is the target.
    std::map<int, listener_t> listeners;  ///< By id.
    int next_listener_id = 1;  ///< The next add_listener() id.
    state_t last_state {};  ///< What listeners were last told.
    std::function<void()> stream_mute_handler;  ///< What a `stream_mute` line calls.

    /**
     * @brief The state, with the mutex held.
     *
     * @return The state.
     */
    state_t state_locked() {
      if (sessions.empty()) {
        return {};
      }
      return {true, sessions.back().open};
    }

    /**
     * @brief Tell the listeners when the state changed. Call with the mutex held; it's released.
     *
     * @param lock The held lock.
     */
    void notify(std::unique_lock<std::mutex> &lock) {
      const auto now = state_locked();
      if (now == last_state) {
        return;
      }
      last_state = now;

      std::vector<listener_t> to_call;
      for (const auto &[id, listener] : listeners) {
        to_call.push_back(listener);
      }
      lock.unlock();

      BOOST_LOG(debug) << "Remote overlay menu: "sv << (now.available ? (now.open ? "open"sv : "closed"sv) : "no client takes it"sv);
      for (const auto &listener : to_call) {
        listener(now);
      }
    }

    /**
     * @brief A number from a JSON field, or 0 when it's missing.
     *
     * @param object The object.
     * @param key The field.
     * @param min The smallest value allowed.
     * @param max The largest value allowed.
     * @param value Set to the value.
     * @return False when the field is there but isn't a whole number in range.
     */
    bool get_number(const nlohmann::json &object, const char *key, std::int64_t min, std::int64_t max, std::int64_t &value) {
      value = 0;
      const auto it = object.find(key);
      if (it == object.end()) {
        return true;
      }
      if (!it->is_number_integer()) {
        return false;
      }
      value = it->get<std::int64_t>();
      return value >= min && value <= max;
    }
  }  // namespace

  void session_started(const void *session, queue_t queue) {
    std::unique_lock lock {mutex};
    std::erase_if(sessions, [session](const session_entry_t &entry) {
      return entry.session == session;
    });
    sessions.push_back({session, std::move(queue), false});
    notify(lock);
  }

  void session_ended(const void *session) {
    std::unique_lock lock {mutex};
    if (std::erase_if(sessions, [session](const session_entry_t &entry) {
          return entry.session == session;
        }) == 0) {
      return;
    }
    notify(lock);
  }

  void set_menu_open(const void *session, bool open) {
    std::unique_lock lock {mutex};
    const auto it = std::ranges::find(sessions, session, &session_entry_t::session);
    if (it == sessions.end()) {
      return;
    }
    it->open = open;
    notify(lock);
  }

  state_t state() {
    std::lock_guard lock {mutex};
    return state_locked();
  }

  int add_listener(listener_t listener) {
    std::lock_guard lock {mutex};
    const auto id = next_listener_id++;
    listeners.emplace(id, std::move(listener));
    return id;
  }

  void remove_listener(int id) {
    std::lock_guard lock {mutex};
    listeners.erase(id);
  }

  bool send(const message_t &message) {
    std::lock_guard lock {mutex};
    if (sessions.empty()) {
      return false;
    }

    auto &target = sessions.back();
    if (message.action != action_e::toggle && !target.open) {
      return false;
    }

    auto copy = message;
    copy.buttons &= BUTTON_MASK;
    return target.queue->raise(copy);
  }

  void set_stream_mute_handler(std::function<void()> handler) {
    std::lock_guard lock {mutex};
    stream_mute_handler = std::move(handler);
  }

  std::string handle_line(std::string_view line) {
    const auto object = nlohmann::json::parse(line, nullptr, false);
    if (object.is_discarded() || !object.is_object()) {
      return "not a JSON object";
    }

    const auto type = object.find("type");
    if (type == object.end() || !type->is_string()) {
      return "no type";
    }

    message_t message {};
    const auto &name = type->get_ref<const std::string &>();
    if (name == "stream_mute") {
      std::function<void()> handler;
      {
        std::lock_guard lock {mutex};
        handler = stream_mute_handler;
      }
      // Called without the lock: reading the mute files takes the plugins' own lock
      if (handler) {
        handler();
      }
      return {};
    }
    if (name == "toggle") {
      message.action = action_e::toggle;
    } else if (name == "input") {
      message.action = action_e::input;
    } else if (name == "close") {
      message.action = action_e::close;
    } else {
      return "unknown type " + name;
    }

    std::int64_t buttons;
    std::int64_t x;
    std::int64_t y;
    constexpr std::int64_t stick_min = std::numeric_limits<std::int16_t>::min();
    constexpr std::int64_t stick_max = std::numeric_limits<std::int16_t>::max();
    if (!get_number(object, "buttons", 0, BUTTON_MASK, buttons)) {
      return "buttons must be a whole number from 0 to 16777215";
    }
    if (!get_number(object, "lx", stick_min, stick_max, x) || !get_number(object, "ly", stick_min, stick_max, y)) {
      return "lx and ly must be whole numbers from -32768 to 32767";
    }
    message.buttons = (std::uint32_t) buttons;
    message.left_stick_x = (std::int16_t) x;
    message.left_stick_y = (std::int16_t) y;

    if (message.action == action_e::toggle) {
      BOOST_LOG(info) << "Remote overlay menu: toggled by a gamepad on this PC"sv;
    }
    send(message);
    return {};
  }

  std::string state_line(const state_t &state) {
    return nlohmann::json {{"type", "state"}, {"available", state.available}, {"open", state.open}}.dump() + "\n";
  }

  void reset() {
    std::lock_guard lock {mutex};
    sessions.clear();
    listeners.clear();
    last_state = {};
    stream_mute_handler = {};
  }
}  // namespace remote_menu
