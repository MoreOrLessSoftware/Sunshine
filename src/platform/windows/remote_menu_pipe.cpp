/**
 * @file src/platform/windows/remote_menu_pipe.cpp
 * @brief The named pipe producers use to work a client's overlay menu (see remote_menu.h).
 */
// standard includes
#include <deque>
#include <set>
#include <thread>

// lib includes (Boost.Asio includes winsock2.h, which must come before Windows.h)
#include <boost/asio.hpp>
#include <boost/asio/windows/overlapped_ptr.hpp>
#include <boost/asio/windows/stream_handle.hpp>

// platform includes
#include <Windows.h>

// sddl.h needs Windows.h first
#include <sddl.h>

// local includes
#include "src/logging.h"
#include "src/remote_menu.h"

using namespace std::literals;
namespace asio = boost::asio;

namespace remote_menu {
  namespace {
    /**
     * @brief The longest line a producer may send.
     */
    constexpr std::size_t MAX_LINE = 4096;

    /**
     * @brief One connected producer.
     */
    class client_t: public std::enable_shared_from_this<client_t> {
    public:
      /**
       * @brief Wrap a connected pipe instance.
       *
       * @param pipe The pipe instance.
       * @param clients The set this client removes itself from when it disconnects.
       */
      client_t(asio::windows::stream_handle pipe, std::set<std::shared_ptr<client_t>> &clients):
          _pipe {std::move(pipe)},
          _input {MAX_LINE},
          _clients {clients} {
      }

      /**
       * @brief Tell the producer the state and start reading its lines.
       */
      void start() {
        send(state_line(state()));
        read();
      }

      /**
       * @brief Queue a line for the producer. Call on the server's thread.
       *
       * @param line The line, with its newline.
       */
      void send(std::string line) {
        _output.push_back(std::move(line));
        if (_output.size() == 1) {
          write();
        }
      }

      /**
       * @brief Disconnect the producer.
       */
      void close() {
        boost::system::error_code ec;
        _pipe.close(ec);
        _clients.erase(shared_from_this());
      }

    private:
      /**
       * @brief Read the next line.
       */
      void read() {
        asio::async_read_until(_pipe, _input, '\n', [self = shared_from_this()](const boost::system::error_code &ec, std::size_t length) {
          if (ec) {
            if (ec != asio::error::operation_aborted) {
              BOOST_LOG(debug) << "Remote overlay menu: a producer disconnected: "sv << ec.message();
            }
            self->close();
            return;
          }

          std::string line {asio::buffers_begin(self->_input.data()), asio::buffers_begin(self->_input.data()) + length - 1};
          self->_input.consume(length);
          if (!line.empty() && line.back() == '\r') {
            line.pop_back();
          }

          if (!line.empty()) {
            if (const auto error = handle_line(line); !error.empty()) {
              BOOST_LOG(warning) << "Remote overlay menu: ignored a line from a producer: "sv << error;
            }
          }
          self->read();
        });
      }

      /**
       * @brief Write the first queued line, then the rest.
       */
      void write() {
        asio::async_write(_pipe, asio::buffer(_output.front()), [self = shared_from_this()](const boost::system::error_code &ec, std::size_t) {
          if (ec) {
            self->close();
            return;
          }
          self->_output.pop_front();
          if (!self->_output.empty()) {
            self->write();
          }
        });
      }

      asio::windows::stream_handle _pipe;  ///< The connected pipe instance.
      asio::streambuf _input;  ///< Unread input, at most MAX_LINE bytes.
      std::deque<std::string> _output;  ///< Lines not yet written.
      std::set<std::shared_ptr<client_t>> &_clients;  ///< The server's clients.
    };

    /**
     * @brief Accepts producers on the pipe and tells them each state change.
     */
    class server_t: public platf::deinit_t {
    public:
      /**
       * @brief Prepare a server for a pipe name.
       *
       * @param pipe_name The pipe's name.
       */
      explicit server_t(std::wstring pipe_name):
          _pipe_name {std::move(pipe_name)},
          _work {asio::make_work_guard(_io)} {
      }

      /**
       * @brief Stop serving and disconnect every producer.
       */
      ~server_t() override {
        remove_listener(_listener);
        asio::post(_io, [this]() {
          for (const auto &client : std::set {_clients}) {
            client->close();
          }
          boost::system::error_code ec;
          if (_pending) {
            _pending->close(ec);
          }
          _work.reset();
          _io.stop();
        });
        if (_thread.joinable()) {
          _thread.join();
        }
        if (_security) {
          LocalFree(_security);
        }
      }

      server_t(const server_t &) = delete;
      server_t &operator=(const server_t &) = delete;

      /**
       * @brief Create the first pipe instance and start the server's thread.
       *
       * @return False when the pipe couldn't be created (another program may own the name).
       */
      bool start() {
        // Only SYSTEM, administrators and the pipe's owner (Sunshine's own account) may connect:
        // a producer can pick the menu's actions
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;OW)", SDDL_REVISION_1, &_security, nullptr)) {
          BOOST_LOG(error) << "Remote overlay menu: couldn't make the pipe's security descriptor: "sv << GetLastError();
          return false;
        }

        if (!accept(true)) {
          return false;
        }

        _listener = add_listener([this](const state_t &state) {
          asio::post(_io, [this, line = state_line(state)]() {
            for (const auto &client : _clients) {
              client->send(line);
            }
          });
        });

        _thread = std::thread {[this]() {
          platf::set_thread_name("remote_menu::pipe");
          _io.run();
        }};
        return true;
      }

    private:
      /**
       * @brief Create a pipe instance and wait for a producer on it.
       *
       * @param first Whether it's the server's first instance, which must own the name.
       * @return False when the instance couldn't be created.
       */
      bool accept(bool first) {
        SECURITY_ATTRIBUTES attributes {sizeof(attributes), _security, FALSE};
        auto handle = CreateNamedPipeW(
          _pipe_name.c_str(),
          PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
          PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
          PIPE_UNLIMITED_INSTANCES,
          4096,
          4096,
          0,
          &attributes
        );
        if (handle == INVALID_HANDLE_VALUE) {
          BOOST_LOG(error) << "Remote overlay menu: couldn't create the pipe: "sv << GetLastError();
          return false;
        }

        _pending = std::make_unique<asio::windows::stream_handle>(_io, handle);
        asio::windows::overlapped_ptr overlapped {_io, [this](const boost::system::error_code &ec, std::size_t) {
                                                    connected(ec);
                                                  }};
        if (ConnectNamedPipe(_pending->native_handle(), overlapped.get())) {
          overlapped.complete({}, 0);
        } else if (const auto error = GetLastError(); error == ERROR_IO_PENDING) {
          overlapped.release();
        } else if (error == ERROR_PIPE_CONNECTED) {
          overlapped.complete({}, 0);
        } else {
          overlapped.complete(boost::system::error_code {(int) error, asio::error::get_system_category()}, 0);
        }
        return true;
      }

      /**
       * @brief A producer connected to the pending instance: serve it, and wait for the next.
       *
       * @param ec Why it failed, if it did.
       */
      void connected(const boost::system::error_code &ec) {
        if (ec == asio::error::operation_aborted || !_pending) {
          return;
        }

        if (ec) {
          BOOST_LOG(warning) << "Remote overlay menu: a producer failed to connect: "sv << ec.message();
          boost::system::error_code ignored;
          _pending->close(ignored);
        } else {
          BOOST_LOG(info) << "Remote overlay menu: a producer connected"sv;
          auto client = std::make_shared<client_t>(std::move(*_pending), _clients);
          _clients.insert(client);
          client->start();
        }
        _pending.reset();

        if (!accept(false)) {
          BOOST_LOG(error) << "Remote overlay menu: no longer accepting producers"sv;
        }
      }

      std::wstring _pipe_name;  ///< The pipe's name.
      PSECURITY_DESCRIPTOR _security = nullptr;  ///< Who may connect.
      asio::io_context _io;  ///< Runs every pipe operation, on _thread.
      asio::executor_work_guard<asio::io_context::executor_type> _work;  ///< Keeps _io running while waiting.
      std::unique_ptr<asio::windows::stream_handle> _pending;  ///< The instance waiting for a producer.
      std::set<std::shared_ptr<client_t>> _clients;  ///< Connected producers.
      int _listener = 0;  ///< The state listener's id.
      std::thread _thread;  ///< Runs _io.
    };
  }  // namespace

  std::unique_ptr<platf::deinit_t> start_pipe_server(const wchar_t *pipe_name) {
    auto server = std::make_unique<server_t>(pipe_name);
    if (!server->start()) {
      return nullptr;
    }
    BOOST_LOG(info) << "Remote overlay menu: waiting for producers"sv;
    return server;
  }
}  // namespace remote_menu
