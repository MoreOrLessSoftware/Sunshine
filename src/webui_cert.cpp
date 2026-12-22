/**
 * @file src/webui_cert.cpp
 * @brief Definitions for the Web UI's certificate and the local certificate authority that signs it.
 */
// standard includes
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <format>
#include <mutex>
#include <system_error>
#include <utility>
#include <vector>

// lib includes
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

// local includes
#include "crypto.h"
#include "file_handler.h"
#include "logging.h"
#include "platform/common.h"
#include "webui_cert.h"

#ifdef _WIN32
  #include "platform/windows/cert_store.h"
  #include "platform/windows/utf_utils.h"
#endif

using namespace std::literals;

namespace webui_cert {
  namespace {
    namespace ip = boost::asio::ip;

    constexpr long DAY = 60 * 60 * 24;  ///< Seconds in a day.

    /**
     * @brief Private address ranges the authority may vouch for, in OpenSSL's name constraint syntax.
     */
    constexpr std::array PRIVATE_RANGES {
      "10.0.0.0/255.0.0.0"sv,
      "100.64.0.0/255.192.0.0"sv,
      "127.0.0.0/255.0.0.0"sv,
      "172.16.0.0/255.240.0.0"sv,
      "192.168.0.0/255.255.0.0"sv,
      "::1/ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"sv,
      "fc00::/fe00::"sv,
    };

    /**
     * @brief A certificate and its private key.
     */
    struct credentials_t {
      crypto::x509_t cert;  ///< Certificate.
      crypto::pkey_t pkey;  ///< Private key.
    };

    /**
     * @brief Get the status shared between the Web UI and pairing servers.
     *
     * @return The status and its mutex.
     */
    auto &shared_status() {
      static struct {
        std::mutex mutex;  ///< Guards `status`.
        status_t status;  ///< Status of the certificate in use.
      } current;

      return current;
    }

    /**
     * @brief Tell whether an address is in one of `PRIVATE_RANGES`.
     *
     * @param address The address.
     * @return True when the authority may vouch for it.
     */
    bool is_private(const ip::address &address) {
      if (address.is_loopback()) {
        return true;
      }
      if (address.is_v6()) {
        return (address.to_v6().to_bytes()[0] & 0xfe) == 0xfc;
      }
      const auto bytes = address.to_v4().to_bytes();
      return bytes[0] == 10 ||
             (bytes[0] == 100 && (bytes[1] & 0xc0) == 64) ||
             (bytes[0] == 172 && (bytes[1] & 0xf0) == 16) ||
             (bytes[0] == 192 && bytes[1] == 168);
    }

    /**
     * @brief Generate a P-256 private key.
     *
     * @return The key, or null on failure.
     */
    crypto::pkey_t generate_key() {
      crypto::pkey_ctx_t ctx {EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr)};
      crypto::pkey_t pkey;
      if (!ctx || EVP_PKEY_keygen_init(ctx.get()) <= 0 || EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx.get(), NID_X9_62_prime256v1) <= 0 || EVP_PKEY_keygen(ctx.get(), &pkey) <= 0) {
        return {};
      }
      return pkey;
    }

    /**
     * @brief Add an extension to a certificate.
     *
     * @param cert Certificate to extend.
     * @param issuer Certificate that signs it.
     * @param nid Extension type.
     * @param value Extension value in OpenSSL's configuration syntax.
     * @return True on success.
     */
    bool add_extension(X509 *cert, X509 *issuer, int nid, const std::string &value) {
      X509V3_CTX ctx;
      X509V3_set_ctx_nodb(&ctx);
      X509V3_set_ctx(&ctx, issuer, cert, nullptr, nullptr, 0);
      auto *extension = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value.c_str());
      if (!extension) {
        return false;
      }
      const bool added = X509_add_ext(cert, extension, -1) == 1;
      X509_EXTENSION_free(extension);
      return added;
    }

    /**
     * @brief Start a certificate with a new key, a random serial number, a subject and a lifetime.
     *
     * @param common_name Subject common name, cut to the 64 characters allowed.
     * @param days Lifetime in days.
     * @param now Current time; the certificate is valid from a day earlier, for devices with a slow clock.
     * @return The unsigned certificate and key; both null on failure.
     */
    credentials_t start_certificate(const std::string &common_name, int days, std::time_t now) {
      credentials_t creds {crypto::x509_t {X509_new()}, generate_key()};
      crypto::bignum_t serial {BN_new()};
      // Built separately, as OpenSSL 4 only gives read access to the certificate's own name
      util::safe_ptr<X509_NAME, X509_NAME_free> subject {X509_NAME_new()};
      if (!creds.cert || !creds.pkey || !serial || !subject) {
        return {};
      }

      auto *cert = creds.cert.get();
      const auto name = common_name.substr(0, 64);
      if (X509_set_version(cert, 2) != 1 ||
          BN_rand(serial.get(), 159, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY) != 1 ||
          !BN_to_ASN1_INTEGER(serial.get(), X509_get_serialNumber(cert)) ||
          !X509_time_adj_ex(X509_getm_notBefore(cert), -1, 0, &now) ||
          !X509_time_adj_ex(X509_getm_notAfter(cert), days - 1, 0, &now) ||
          X509_set_pubkey(cert, creds.pkey.get()) != 1 ||
          X509_NAME_add_entry_by_txt(subject.get(), "O", MBSTRING_UTF8, reinterpret_cast<const unsigned char *>("Sunshine"), -1, -1, 0) != 1 ||
          X509_NAME_add_entry_by_txt(subject.get(), "CN", MBSTRING_UTF8, reinterpret_cast<const unsigned char *>(name.data()), static_cast<int>(name.size()), -1, 0) != 1 ||
          X509_set_subject_name(cert, subject.get()) != 1) {
        return {};
      }
      return creds;
    }

    /**
     * @brief Make a certificate authority limited to an identity's names and private addresses.
     *
     * @param identity The identity.
     * @param now Current time.
     * @return The authority; its certificate is null on failure.
     */
    credentials_t make_authority(const identity_t &identity, std::time_t now) {
      auto ca = start_certificate("Sunshine Web UI CA - " + (identity.dns.empty() ? "localhost"s : identity.dns.front()), CA_DAYS, now);
      if (!ca.cert) {
        return {};
      }

      std::string constraints = "critical";
      for (const auto &name : identity.dns) {
        constraints += ",permitted;DNS:" + name;
      }
      for (const auto &range : PRIVATE_RANGES) {
        constraints += ",permitted;IP:" + std::string {range};
      }

      auto *cert = ca.cert.get();
      if (X509_set_issuer_name(cert, X509_get_subject_name(cert)) != 1 ||
          !add_extension(cert, cert, NID_basic_constraints, "critical,CA:TRUE,pathlen:0") ||
          !add_extension(cert, cert, NID_key_usage, "critical,keyCertSign,cRLSign") ||
          !add_extension(cert, cert, NID_subject_key_identifier, "hash") ||
          !add_extension(cert, cert, NID_name_constraints, constraints) ||
          X509_sign(cert, ca.pkey.get(), EVP_sha256()) == 0) {
        return {};
      }
      return ca;
    }

    /**
     * @brief Issue a Web UI certificate.
     *
     * @param ca The authority.
     * @param identity Names and addresses it covers.
     * @param now Current time.
     * @return The certificate and key; the certificate is null on failure.
     */
    credentials_t issue(credentials_t &ca, const identity_t &identity, std::time_t now) {
      auto leaf = start_certificate(identity.dns.empty() ? "localhost"s : identity.dns.front(), LEAF_DAYS, now);
      if (!leaf.cert) {
        return {};
      }

      std::string names;
      for (const auto &name : identity.dns) {
        names += (names.empty() ? "DNS:" : ",DNS:") + name;
      }
      for (const auto &address : identity.addresses) {
        names += (names.empty() ? "IP:" : ",IP:") + address;
      }

      auto *cert = leaf.cert.get();
      if (X509_set_issuer_name(cert, X509_get_subject_name(ca.cert.get())) != 1 ||
          !add_extension(cert, ca.cert.get(), NID_basic_constraints, "critical,CA:FALSE") ||
          !add_extension(cert, ca.cert.get(), NID_key_usage, "critical,digitalSignature") ||
          !add_extension(cert, ca.cert.get(), NID_ext_key_usage, "serverAuth") ||
          !add_extension(cert, ca.cert.get(), NID_subject_key_identifier, "hash") ||
          !add_extension(cert, ca.cert.get(), NID_authority_key_identifier, "keyid:always") ||
          !add_extension(cert, ca.cert.get(), NID_subject_alt_name, names) ||
          X509_sign(cert, ca.pkey.get(), EVP_sha256()) == 0) {
        return {};
      }
      return leaf;
    }

    /**
     * @brief Verify a certificate against an authority.
     *
     * @param cert Certificate to check.
     * @param ca Authority certificate.
     * @param now Time to check at.
     * @return True when the chain verifies for a web server.
     */
    bool verify(X509 *cert, X509 *ca, std::time_t now) {
      crypto::x509_store_t store {X509_STORE_new()};
      crypto::x509_store_ctx_t ctx {X509_STORE_CTX_new()};
      if (!cert || !ca || !store || !ctx || X509_STORE_add_cert(store.get(), ca) != 1 || X509_STORE_CTX_init(ctx.get(), store.get(), cert, nullptr) != 1) {
        return false;
      }
      X509_STORE_CTX_set_time(ctx.get(), 0, now);
      X509_STORE_CTX_set_purpose(ctx.get(), X509_PURPOSE_SSL_SERVER);
      return X509_verify_cert(ctx.get()) == 1;
    }

    /**
     * @brief Load a certificate and its key.
     *
     * @param cert_file Certificate file.
     * @param pkey_file Private key file.
     * @return The pair; both null when missing, unreadable or not belonging together.
     */
    credentials_t load(const std::filesystem::path &cert_file, const std::filesystem::path &pkey_file) {
      std::error_code ec;
      if (!std::filesystem::exists(cert_file, ec) || !std::filesystem::exists(pkey_file, ec)) {
        return {};
      }
      credentials_t creds {crypto::x509(file_handler::read_file(cert_file.string().c_str())), crypto::pkey(file_handler::read_file(pkey_file.string().c_str()))};
      if (!creds.cert || !creds.pkey || X509_check_private_key(creds.cert.get(), creds.pkey.get()) != 1) {
        return {};
      }
      return creds;
    }

    /**
     * @brief Tell whether a certificate covers an identity.
     *
     * @param cert The certificate.
     * @param identity The identity.
     * @return True when every name and address is in the certificate.
     */
    bool covers(X509 *cert, const identity_t &identity) {
      return std::ranges::all_of(identity.dns, [cert](const auto &name) {
               return X509_check_host(cert, name.data(), name.size(), X509_CHECK_FLAG_NEVER_CHECK_SUBJECT, nullptr) == 1;
             }) &&
             std::ranges::all_of(identity.addresses, [cert](const auto &address) {
               return X509_check_ip_asc(cert, address.c_str(), 0) == 1;
             });
    }

    /**
     * @brief Write a private key or certificate, readable only by its owner when it is a key.
     *
     * @param file File to write.
     * @param pem Contents.
     * @param secret Whether it is a private key.
     * @return True on success.
     */
    bool write(const std::filesystem::path &file, const std::string &pem, bool secret) {
      namespace fs = std::filesystem;
      std::error_code ec;
      fs::create_directories(file.parent_path(), ec);
      if (secret) {
        // Restrict the file before the key is in it
        if (file_handler::write_file(file.string().c_str(), "") != 0) {
          return false;
        }
        fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
        if (ec) {
          return false;
        }
      }
      return file_handler::write_file(file.string().c_str(), pem) == 0;
    }
  }  // namespace

  identity_t make_identity(std::string_view host_name, const std::vector<std::string> &addresses) {
    identity_t identity;
    const auto add = [](std::vector<std::string> &list, const std::string &item) {
      if (std::ranges::find(list, item) == list.end()) {
        list.push_back(item);
      }
    };

    std::string host {host_name.substr(0, host_name.find('.'))};
    std::ranges::transform(host, host.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    const bool valid = !host.empty() && host.size() <= 63 && std::ranges::all_of(host, [](unsigned char c) {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
    if (valid) {
      add(identity.dns, host);
      add(identity.dns, host + ".local");
    }
    add(identity.dns, "localhost");

    add(identity.addresses, "127.0.0.1");
    add(identity.addresses, "::1");
    for (const auto &text : addresses) {
      boost::system::error_code ec;
      const auto address = ip::make_address(text, ec);
      if (!ec && is_private(address) && !address.is_loopback()) {
        add(identity.addresses, address.to_string());
      }
    }
    return identity;
  }

  identity_t host_identity() {
    const auto host_name = platf::get_host_name();
    std::vector<std::string> addresses;
    boost::asio::io_context io;
    boost::system::error_code ec;

    ip::tcp::resolver resolver {io};
    for (const auto &entry : resolver.resolve(host_name, "", ec)) {
      addresses.push_back(entry.endpoint().address().to_string());
    }

    // The host's name may resolve only to a loopback address, so also ask which address it reaches the LAN from.
    // Connecting a UDP socket picks a route without sending anything.
    ip::udp::socket socket {io};
    socket.open(ip::udp::v4(), ec);
    if (!ec) {
      socket.connect({ip::make_address_v4("10.255.255.255"), 9}, ec);
    }
    if (!ec) {
      if (const auto local = socket.local_endpoint(ec); !ec) {
        addresses.push_back(local.address().to_string());
      }
    }
    return make_identity(host_name, addresses);
  }

  std::vector<std::string> origins(const identity_t &identity, int port) {
    std::vector<std::string> list;
    for (const auto &name : identity.dns) {
      list.push_back(std::format("https://{}:{}", name, port));
    }
    for (const auto &address : identity.addresses) {
      const bool v6 = address.find(':') != std::string::npos;
      list.push_back(v6 ? std::format("https://[{}]:{}", address, port) : std::format("https://{}:{}", address, port));
    }
    return list;
  }

  files_t files_in(const std::filesystem::path &dir) {
    return {dir / "webui_cert.pem", dir / "webui_key.pem", dir / "webui_ca_cert.pem", dir / "webui_ca_key.pem"};
  }

  result_e ensure(const files_t &files, const identity_t &identity, std::time_t now) {
    auto ca = load(files.ca_cert, files.ca_pkey);
    if (ca.cert) {
      auto leaf = load(files.cert, files.pkey);
      const std::time_t renew_at = now + RENEW_DAYS * DAY;
      if (leaf.cert && covers(leaf.cert.get(), identity) && verify(leaf.cert.get(), ca.cert.get(), now) && verify(leaf.cert.get(), ca.cert.get(), renew_at)) {
        return result_e::unchanged;
      }
    }

    auto result = result_e::issued;
    credentials_t leaf;
    if (ca.cert) {
      // Also checked at the new certificate's end, so that the authority outlives it
      leaf = issue(ca, identity, now);
      if (!verify(leaf.cert.get(), ca.cert.get(), now) || !verify(leaf.cert.get(), ca.cert.get(), now + (LEAF_DAYS - 2) * DAY)) {
        ca = {};
      }
    }
    if (!ca.cert) {
      result = result_e::new_authority;
      ca = make_authority(identity, now);
      if (ca.cert) {
        leaf = issue(ca, identity, now);
      }
      if (!ca.cert || !verify(leaf.cert.get(), ca.cert.get(), now)) {
        BOOST_LOG(error) << "Web UI: couldn't make a certificate"sv;
        return result_e::failed;
      }
    }

    const auto ca_pem = crypto::pem(ca.cert);
    const bool written = (result != result_e::new_authority || (write(files.ca_pkey, crypto::pem(ca.pkey), true) && write(files.ca_cert, ca_pem, false))) &&
                         write(files.pkey, crypto::pem(leaf.pkey), true) &&
                         write(files.cert, crypto::pem(leaf.cert) + ca_pem, false);
    if (!written) {
      BOOST_LOG(error) << "Web UI: couldn't write the certificate to ["sv << files.cert.string() << ']';
      return result_e::failed;
    }
    return result;
  }

  bool usable(const std::filesystem::path &cert, const std::filesystem::path &pkey) {
    return static_cast<bool>(load(cert, pkey).cert);
  }

  void set_status(status_t status) {
    auto &current = shared_status();
    std::scoped_lock lock(current.mutex);
    current.status = std::move(status);
  }

  status_t status() {
    auto &current = shared_status();
    std::scoped_lock lock(current.mutex);
    return current.status;
  }

  bool verify_chain(std::string_view cert_pem, std::string_view ca_pem, std::time_t now) {
    auto cert = crypto::x509(cert_pem);
    auto ca = crypto::x509(ca_pem);
    return verify(cert.get(), ca.get(), now);
  }

  std::string fingerprint(std::string_view cert_pem) {
    auto cert = crypto::x509(cert_pem);
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest {};
    unsigned int size = 0;
    if (!cert || X509_digest(cert.get(), EVP_sha256(), digest.data(), &size) != 1) {
      return {};
    }
    std::string text;
    for (unsigned int i = 0; i < size; ++i) {
      text += std::format("{}{:02X}", i == 0 ? "" : ":", digest[i]);
    }
    return text;
  }

  namespace {
    /**
     * @brief The store `trust()` uses, with the lock that guards it.
     */
    struct shared_trust_store_t {
      std::mutex mutex;  ///< Guards `store`.
      trust_store_t store;  ///< The store.
    };

    /**
     * @brief Get the store `trust()` uses.
     *
     * @return The store and its lock.
     */
    shared_trust_store_t &shared_trust_store() {
      static shared_trust_store_t store;
      return store;
    }

#ifdef _WIN32
    /**
     * @brief Get a copy of the store `trust()` uses.
     *
     * @return The store.
     */
    trust_store_t current_trust_store() {
      auto &shared = shared_trust_store();
      std::scoped_lock lock(shared.mutex);
      return shared.store;
    }

    /**
     * @brief Get the store in the form the platform code takes.
     *
     * @return The store.
     */
    platf::cert_store::store_t platform_store() {
      const auto store = current_trust_store();
      return {store.machine, utf_utils::from_utf8(store.name)};
    }

    /**
     * @brief Get the DER encoding of a certificate.
     *
     * @param cert_pem Certificate PEM.
     * @return The encoding, or empty when the PEM is not a certificate.
     */
    std::vector<std::uint8_t> der(std::string_view cert_pem) {
      auto cert = crypto::x509(cert_pem);
      const int size = cert ? i2d_X509(cert.get(), nullptr) : 0;
      if (size <= 0) {
        return {};
      }
      std::vector<std::uint8_t> bytes(size);
      auto *out = bytes.data();
      i2d_X509(cert.get(), &out);
      return bytes;
    }
#endif
  }  // namespace

  void set_trust_store(trust_store_t store) {
    auto &shared = shared_trust_store();
    std::scoped_lock lock(shared.mutex);
    shared.store = std::move(store);
  }

#ifdef _WIN32
  bool trust_supported() {
    return true;
  }

  bool trust(std::string_view ca_pem) {
    const auto bytes = der(ca_pem);
    return !bytes.empty() && platf::cert_store::add_marked(platform_store(), bytes, utf_utils::from_utf8(std::string {TRUST_MARKER}));
  }

  bool untrust() {
    return platf::cert_store::remove_marked(platform_store(), utf_utils::from_utf8(std::string {TRUST_MARKER}));
  }

  bool trusted(std::string_view ca_pem) {
    const auto bytes = der(ca_pem);
    return !bytes.empty() && platf::cert_store::contains(platform_store(), bytes);
  }
#else
  bool trust_supported() {
    return false;
  }

  bool trust(std::string_view) {
    return false;
  }

  bool untrust() {
    return true;
  }

  bool trusted(std::string_view) {
    return false;
  }
#endif
}  // namespace webui_cert
