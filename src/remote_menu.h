/**
 * @file src/remote_menu.h
 * @brief Declarations for working a client's overlay menu from gamepads connected to the host.
 *
 * A program that feeds a gamepad on the host (a producer, like the Stadia Controller plugin's
 * receiver) talks to Sunshine over a local pipe, one JSON object per line. It toggles the
 * overlay menu of the most recently started session whose client takes this input, and works
 * the menu while it is open. Sunshine tells each producer whether there is such a session and
 * whether its menu is open, so the producer keeps the gamepad from the game while it is.
 *
 * A producer that changed a plugin's mute file (the manifest's `mute_stream_file`) also says so
 * on the pipe, and Sunshine reads the mute files again (see set_stream_mute_handler()).
 */
#pragma once

// standard includes
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

// local includes
#include "platform/common.h"
#include "thread_safe.h"

namespace remote_menu {
  /**
   * @brief What a message to the client's overlay menu does (LI_REMOTE_MENU_* on the client).
   */
  enum class action_e : std::uint8_t {
    toggle = 0,  ///< Open the menu, or close it when it's open.
    input = 1,  ///< The gamepad's state changed while the menu is open.
    close = 2,  ///< Close the menu (the gamepad went away).
  };

  /**
   * @brief One message for a session's client, sent as control stream message 0x5506.
   */
  struct message_t {
    action_e action;  ///< What the message does.
    std::uint32_t buttons;  ///< The gamepad's buttons as Moonlight button flags.
    std::int16_t left_stick_x;  ///< The left stick's X axis, right positive.
    std::int16_t left_stick_y;  ///< The left stick's Y axis, up positive.
  };

  /**
   * @brief A session's queue of messages, drained by the control stream.
   */
  using queue_t = std::shared_ptr<safe::queue_t<message_t>>;

  /**
   * @brief What producers are told.
   */
  struct state_t {
    bool available;  ///< A session's client takes overlay menu input from host gamepads.
    bool open;  ///< That session's overlay menu is open.

    /**
     * @brief Compare two states.
     *
     * @param other The state to compare with.
     * @return True when both fields match.
     */
    bool operator==(const state_t &other) const = default;
  };

  /**
   * @brief Called with the new state each time it changes.
   */
  using listener_t = std::function<void(const state_t &)>;

  /**
   * @brief Mask of the Moonlight button flags a message carries (24 bits).
   */
  constexpr std::uint32_t BUTTON_MASK = 0xFFFFFF;

  /**
   * @brief Add a session whose client takes overlay menu input. It becomes the target.
   *
   * @param session The session, used only as a key.
   * @param queue Where its messages go.
   */
  void session_started(const void *session, queue_t queue);

  /**
   * @brief Remove a session. Removing one that isn't there does nothing.
   *
   * @param session The session.
   */
  void session_ended(const void *session);

  /**
   * @brief Record whether a session's overlay menu is open, as its client reported (0x5507).
   *
   * @param session The session.
   * @param open Whether the menu is open.
   */
  void set_menu_open(const void *session, bool open);

  /**
   * @brief The state producers are told: about the most recently started session.
   *
   * @return The current state.
   */
  state_t state();

  /**
   * @brief Add a listener for state changes.
   *
   * @param listener Called with each new state, from whichever thread changed it.
   * @return An id for remove_listener().
   */
  int add_listener(listener_t listener);

  /**
   * @brief Remove a listener.
   *
   * @param id The id add_listener() returned.
   */
  void remove_listener(int id);

  /**
   * @brief Send a message to the target session's client.
   *
   * Input and close go only while that session's menu is open.
   *
   * @param message The message.
   * @return True when it was queued for a session.
   */
  bool send(const message_t &message);

  /**
   * @brief Set what a `stream_mute` line from a producer calls.
   *
   * @param handler Reads the plugins' mute files again, or an empty function to ignore those lines.
   */
  void set_stream_mute_handler(std::function<void()> handler);

  /**
   * @brief Handle one line from a producer.
   *
   * The line is a JSON object: `{"type": "toggle" | "input" | "close", "buttons": N, "lx": X, "ly": Y}`.
   * buttons are Moonlight button flags, lx and ly the left stick (-32768..32767, up positive);
   * each defaults to 0. `{"type": "stream_mute"}` says a plugin's mute file changed: it calls the
   * handler set by set_stream_mute_handler().
   *
   * @param line The line, without its newline.
   * @return An empty string when the line was valid, otherwise why it wasn't.
   */
  std::string handle_line(std::string_view line);

  /**
   * @brief The line that tells producers a state.
   *
   * @param state The state.
   * @return `{"type":"state","available":A,"open":O}` and a newline.
   */
  std::string state_line(const state_t &state);

  /**
   * @brief Forget every session, listener and the stream mute handler (for tests).
   */
  void reset();

#ifdef _WIN32
  /**
   * @brief The pipe producers connect to.
   */
  constexpr auto PIPE_NAME = L"\\\\.\\pipe\\Sunshine.RemoteMenu";

  /**
   * @brief Start serving producers on a named pipe that only SYSTEM and administrators can open.
   *
   * @param pipe_name The pipe's name.
   * @return The server, which stops when destroyed, or nullptr when the pipe couldn't be created.
   */
  std::unique_ptr<platf::deinit_t> start_pipe_server(const wchar_t *pipe_name = PIPE_NAME);
#endif
}  // namespace remote_menu
