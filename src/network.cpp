/**
 * @file src/network.cpp
 * @brief Definitions for networking related functions.
 */
// standard includes
#include <algorithm>
#include <array>
#include <sstream>

#ifndef _WIN32
  // platform includes
  #include <poll.h>
#endif

// lib includes
#include <enet/time.h>

// local includes
#include "config.h"
#include "logging.h"
#include "network.h"
#include "utility.h"

using namespace std::literals;

namespace ip = boost::asio::ip;

namespace net {
  /**
   * @brief Pc ips v4.
   */
  std::vector<ip::network_v4> pc_ips_v4 {
    ip::make_network_v4("127.0.0.0/8"sv),
  };
  /**
   * @brief Lan ips v4.
   */
  std::vector<ip::network_v4> lan_ips_v4 {
    ip::make_network_v4("192.168.0.0/16"sv),
    ip::make_network_v4("172.16.0.0/12"sv),
    ip::make_network_v4("10.0.0.0/8"sv),
    ip::make_network_v4("100.64.0.0/10"sv),
    ip::make_network_v4("169.254.0.0/16"sv),
  };

  /**
   * @brief Pc ips v6.
   */
  std::vector<ip::network_v6> pc_ips_v6 {
    ip::make_network_v6("::1/128"sv),
  };
  /**
   * @brief Lan ips v6.
   */
  std::vector<ip::network_v6> lan_ips_v6 {
    ip::make_network_v6("fc00::/7"sv),
    ip::make_network_v6("fe80::/64"sv),
  };

  /**
   * @brief Convert configuration text to a network enum value.
   */
  net_e from_enum_string(const std::string_view &view) {
    if (view == "wan") {
      return WAN;
    }
    if (view == "lan") {
      return LAN;
    }

    return PC;
  }

  /**
   * @brief Convert a Boost address family to Sunshine network enum value.
   */
  net_e from_address(const std::string_view &view) {
    auto addr = normalize_address(ip::make_address(view));

    if (addr.is_v6()) {
      for (auto &range : pc_ips_v6) {
        if (range.hosts().find(addr.to_v6()) != range.hosts().end()) {
          return PC;
        }
      }

      for (auto &range : lan_ips_v6) {
        if (range.hosts().find(addr.to_v6()) != range.hosts().end()) {
          return LAN;
        }
      }
    } else {
      for (auto &range : pc_ips_v4) {
        if (range.hosts().find(addr.to_v4()) != range.hosts().end()) {
          return PC;
        }
      }

      for (auto &range : lan_ips_v4) {
        if (range.hosts().find(addr.to_v4()) != range.hosts().end()) {
          return LAN;
        }
      }
    }

    return WAN;
  }

  /**
   * @brief Convert a network enum value to configuration text.
   */
  std::string_view to_enum_string(net_e net) {
    switch (net) {
      case PC:
        return "pc"sv;
      case LAN:
        return "lan"sv;
      case WAN:
        return "wan"sv;
    }

    // avoid warning
    return "wan"sv;
  }

  af_e af_from_enum_string(const std::string_view &view) {
    if (view == "ipv4") {
      return IPV4;
    }
    if (view == "both") {
      return BOTH;
    }

    // avoid warning
    return BOTH;
  }

  af_e get_effective_address_family(const af_e af) {
    if (af != BOTH || config::sunshine.bind_address.empty()) {
      return af;
    }

    boost::system::error_code ec;
    const auto bind_address = ip::make_address(config::sunshine.bind_address, ec);
    return !ec && bind_address.is_v4() ? IPV4 : af;
  }

  std::string_view af_to_any_address_string(const af_e af) {
    switch (af) {
      case IPV4:
        return "0.0.0.0"sv;
      case BOTH:
        return "::"sv;
    }

    // avoid warning
    return "::"sv;
  }

  std::string get_bind_address(const af_e af) {
    // If bind_address is configured, use it
    if (!config::sunshine.bind_address.empty()) {
      return config::sunshine.bind_address;
    }

    // Otherwise use the wildcard address for the given address family
    return std::string(af_to_any_address_string(af));
  }

  boost::asio::ip::address normalize_address(boost::asio::ip::address address) {
    // Convert IPv6-mapped IPv4 addresses into regular IPv4 addresses
    if (address.is_v6()) {
      auto v6 = address.to_v6();
      if (v6.is_v4_mapped()) {
        return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, v6);
      }
    }

    return address;
  }

  std::string addr_to_normalized_string(boost::asio::ip::address address) {
    return normalize_address(address).to_string();
  }

  std::string addr_to_url_escaped_string(boost::asio::ip::address address) {
    address = normalize_address(address);
    if (address.is_v6()) {
      std::stringstream ss;
      ss << '[' << address.to_string() << ']';
      return ss.str();
    } else {
      return address.to_string();
    }
  }

  std::string get_bind_address_url_host() {
    if (config::sunshine.bind_address.empty()) {
      return "localhost";
    }

    boost::system::error_code ec;
    const auto bind_address = ip::make_address(config::sunshine.bind_address, ec);
    return ec ? config::sunshine.bind_address : addr_to_url_escaped_string(bind_address);
  }

  int encryption_mode_for_address(boost::asio::ip::address address) {
    auto nettype = net::from_address(address.to_string());
    if (nettype == net::net_e::PC || nettype == net::net_e::LAN) {
      return config::stream.lan_encryption_mode;
    } else {
      return config::stream.wan_encryption_mode;
    }
  }

  /**
   * @brief Create an ENet host with the requested address family.
   */
  host_t host_create(af_e af, ENetAddress &addr, std::uint16_t port) {
    static std::once_flag enet_init_flag;
    std::call_once(enet_init_flag, []() {
      enet_initialize();
    });

    af = get_effective_address_family(af);
    const auto bind_addr = net::get_bind_address(af);
    enet_address_set_host(&addr, bind_addr.c_str());
    enet_address_set_port(&addr, port);

    // Maximum of 128 clients, which should be enough for anyone
    auto host = host_t {enet_host_create(af == IPV4 ? AF_INET : AF_INET6, &addr, 128, 0, 0, 0)};

    // Enable opportunistic QoS tagging (automatically disables if the network appears to drop tagged packets)
    enet_socket_set_option(host->socket, ENET_SOCKOPT_QOS, 1);

    return host;
  }

  std::shared_ptr<waker_t> waker_t::create() {
    using boost::asio::ip::udp;

    auto waker = std::make_shared<waker_t>();
    const udp::endpoint loopback {boost::asio::ip::address_v4::loopback(), 0};
    try {
      waker->_receiver.open(udp::v4());
      waker->_receiver.bind(loopback);
      waker->_sender.open(udp::v4());
      waker->_sender.bind(loopback);

      // Connected to each other, so nothing else on this PC can cause wake-ups
      waker->_receiver.connect(waker->_sender.local_endpoint());
      waker->_sender.connect(waker->_receiver.local_endpoint());
      waker->_receiver.non_blocking(true);
      waker->_sender.non_blocking(true);
    } catch (const boost::system::system_error &e) {
      BOOST_LOG(warning) << "Couldn't create the control stream wake-up sockets: "sv << e.what();
      return nullptr;
    }
    return waker;
  }

  void waker_t::wake() {
    if (_pending.exchange(true)) {
      return;  // the waiting thread hasn't handled the last wake-up yet
    }

    std::lock_guard lg {_sender_mutex};
    boost::system::error_code ec;
    _sender.send(boost::asio::buffer("", 1), 0, ec);
    if (ec) {
      _pending = false;
    }
  }

  void waker_t::reset() {
    boost::system::error_code ec;
    std::array<char, 16> buffer;
    do {
      _receiver.receive(boost::asio::buffer(buffer), 0, ec);
    } while (!ec);

    // Only cleared once the socket is empty. A wake() before this sent nothing, but the caller looks for work next.
    _pending = false;
  }

  boost::asio::ip::udp::socket::native_handle_type waker_t::native_handle() {
    return _receiver.native_handle();
  }

  /**
   * @brief Get how long an ENet host can be left alone before it has a resend or a ping to send.
   *
   * This mirrors ENet's internal enet_protocol_compute_wait_timeout().
   *
   * @param host ENet host that was just serviced.
   * @param timeout Longest time to wait, in milliseconds.
   * @return Time to wait in milliseconds, at least 1.
   */
  static enet_uint32 host_wait_time(const ENetHost *host, enet_uint32 timeout) {
    for (auto *peer = host->peers; peer < host->peers + host->peerCount; ++peer) {
      if (peer->state == ENET_PEER_STATE_DISCONNECTED || peer->state == ENET_PEER_STATE_ZOMBIE) {
        continue;
      }

      if (!ENET_TIME_LESS(peer->nextTimeout, host->serviceTime)) {
        timeout = std::min<enet_uint32>(timeout, ENET_TIME_DIFFERENCE(peer->nextTimeout, host->serviceTime) + 1);
      }

      enet_uint32 since_last_comm = 0;
      if (peer->lastReceiveTime && peer->lastSendTime) {
        since_last_comm = std::min<enet_uint32>(ENET_TIME_DIFFERENCE(host->serviceTime, peer->lastReceiveTime), ENET_TIME_DIFFERENCE(host->serviceTime, peer->lastSendTime));
      }
      timeout = std::min(timeout, since_last_comm < peer->pingInterval ? peer->pingInterval - since_last_comm : 0);
    }

    return std::max<enet_uint32>(timeout, 1);
  }

  int service_host(ENetHost *host, ENetEvent *event, waker_t *waker, std::chrono::milliseconds timeout) {
    if (!waker) {
      return enet_host_service(host, event, static_cast<enet_uint32>(timeout.count()));
    }

    if (const auto res = enet_host_service(host, event, 0); res != 0) {
      return res;
    }

    const auto wait_time = static_cast<int>(host_wait_time(host, static_cast<enet_uint32>(timeout.count())));
#ifdef _WIN32
    std::array<WSAPOLLFD, 2> sockets {{{host->socket, POLLRDNORM, 0}, {waker->native_handle(), POLLRDNORM, 0}}};
    const auto ready = WSAPoll(sockets.data(), static_cast<ULONG>(sockets.size()), wait_time);
#else
    std::array<pollfd, 2> sockets {{{host->socket, POLLIN, 0}, {waker->native_handle(), POLLIN, 0}}};
    const auto ready = poll(sockets.data(), sockets.size(), wait_time);
#endif
    if (ready > 0 && sockets[1].revents) {
      waker->reset();
    }

    return enet_host_service(host, event, 0);
  }

  /**
   * @brief Destroy an ENet host allocated by host_create().
   */
  void free_host(ENetHost *host) {
    std::for_each(host->peers, host->peers + host->peerCount, [](ENetPeer &peer_ref) {
      ENetPeer *peer = &peer_ref;

      if (peer) {
        enet_peer_disconnect_now(peer, 0);
      }
    });

    enet_host_destroy(host);
  }

  std::uint16_t map_port(int port) {
    // calculate the port from the config port
    auto mapped_port = (std::uint16_t) ((int) config::sunshine.port + port);

    // Ensure port is in the range of 1024-65535
    if (mapped_port < 1024 || mapped_port > 65535) {
      BOOST_LOG(warning) << "Port out of range: "sv << mapped_port;
    }

    return mapped_port;
  }

  /**
   * @brief Returns a string for use as the instance name for mDNS.
   * @param hostname The hostname to use for instance name generation.
   * @return Hostname-based instance name or "Sunshine" if hostname is invalid.
   */
  std::string mdns_instance_name(const std::string_view &hostname) {
    // Start with the unmodified hostname
    std::string instancename {hostname.data(), hostname.size()};

    // Truncate to 63 characters per RFC 6763 section 7.2.
    if (instancename.size() > 63) {
      instancename.resize(63);
    }

    for (auto i = 0; i < instancename.size(); i++) {
      // Replace any spaces with dashes
      if (instancename[i] == ' ') {
        instancename[i] = '-';
      } else if (!std::isalnum(instancename[i]) && instancename[i] != '-') {
        // Stop at the first invalid character
        instancename.resize(i);
        break;
      }
    }

    return !instancename.empty() ? instancename : "Sunshine";
  }
}  // namespace net
