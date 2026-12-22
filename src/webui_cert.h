/**
 * @file src/webui_cert.h
 * @brief Declarations for the Web UI's certificate and the local certificate authority that signs it.
 */
#pragma once

// standard includes
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace webui_cert {
  constexpr int CA_DAYS = 3650;  ///< Lifetime of the certificate authority.
  constexpr int LEAF_DAYS = 397;  ///< Lifetime of the Web UI certificate; browsers and Apple devices limit it.
  constexpr int RENEW_DAYS = 30;  ///< The Web UI certificate is replaced when it has less than this left.

  /**
   * @brief Names and addresses browsers may use to reach this host.
   */
  struct identity_t {
    std::vector<std::string> dns;  ///< Host names.
    std::vector<std::string> addresses;  ///< IP addresses, without brackets.
  };

  /**
   * @brief Files holding the Web UI certificate and its certificate authority.
   */
  struct files_t {
    std::filesystem::path cert;  ///< Web UI certificate, followed by the authority's.
    std::filesystem::path pkey;  ///< Web UI private key.
    std::filesystem::path ca_cert;  ///< Certificate authority certificate, which devices install.
    std::filesystem::path ca_pkey;  ///< Certificate authority private key.
  };

  /**
   * @brief Outcome of `ensure()`.
   */
  enum class result_e {
    unchanged,  ///< The existing certificate is still good.
    issued,  ///< A new certificate was issued by the existing authority.
    new_authority,  ///< A new authority was made, which devices have to install.
    failed  ///< No usable certificate could be made.
  };

  /**
   * @brief Build the identity for a host name and its addresses.
   *
   * Adds `localhost`, the loopback addresses and the host's mDNS name, `<host>.local`. Addresses outside private
   * ranges are left out, because the authority may not vouch for them.
   *
   * @param host_name The host's name.
   * @param addresses The host's IP addresses.
   * @return The identity, without duplicates.
   */
  identity_t make_identity(std::string_view host_name, const std::vector<std::string> &addresses);

  /**
   * @brief Build this host's identity from its current name and addresses.
   *
   * @return The identity.
   */
  identity_t host_identity();

  /**
   * @brief List the origins browsers report for pages loaded from an identity.
   *
   * @param identity The identity.
   * @param port Web UI port.
   * @return Origins such as `https://host.local:47990`.
   */
  std::vector<std::string> origins(const identity_t &identity, int port);

  /**
   * @brief Name the generated certificate files in a folder.
   *
   * @param dir The folder.
   * @return The file paths.
   */
  files_t files_in(const std::filesystem::path &dir);

  /**
   * @brief Make sure the files hold a certificate that covers an identity, issuing one if needed.
   *
   * The authority is kept for as long as it can be, since every device has to install a new one. It is limited by
   * name constraints to this host's names and private addresses, so its key cannot vouch for other sites.
   *
   * @param files The files to check and write.
   * @param identity Names and addresses the certificate must cover.
   * @param now Current time.
   * @return What was done.
   */
  result_e ensure(const files_t &files, const identity_t &identity, std::time_t now = std::time(nullptr));

  /**
   * @brief Tell whether a certificate and private key can be read and belong together.
   *
   * @param cert Certificate file.
   * @param pkey Private key file.
   * @return True when a server can use them.
   */
  bool usable(const std::filesystem::path &cert, const std::filesystem::path &pkey);

  /**
   * @brief What the Web UI tells devices about its certificate.
   */
  struct status_t {
    std::string ca_pem;  ///< Authority to install, or empty when Sunshine did not generate the certificate.
    identity_t identity;  ///< Names and addresses the certificate covers.
  };

  /**
   * @brief Set what `status()` returns.
   *
   * @param status The new status.
   */
  void set_status(status_t status);

  /**
   * @brief Get the status of the certificate in use. Safe to call from any thread.
   *
   * @return A copy of the status.
   */
  status_t status();

  /**
   * @brief Check that a certificate was signed by an authority and may be used by a web server.
   *
   * @param cert_pem Certificate PEM.
   * @param ca_pem Authority certificate PEM.
   * @param now Time to check at.
   * @return True when the chain verifies, name constraints included.
   */
  bool verify_chain(std::string_view cert_pem, std::string_view ca_pem, std::time_t now = std::time(nullptr));

  /**
   * @brief Compute a certificate's SHA-256 fingerprint.
   *
   * @param cert_pem Certificate PEM.
   * @return Colon-separated upper-case hex, or an empty string when the PEM is not a certificate.
   */
  std::string fingerprint(std::string_view cert_pem);

  /**
   * @brief Friendly name of the authority Sunshine adds to this computer's trusted roots, which marks it as Sunshine's.
   */
  constexpr std::string_view TRUST_MARKER = "Sunshine Web UI CA (added by Sunshine)";

  /**
   * @brief Where `trust()` adds the authority.
   */
  struct trust_store_t {
    bool machine = true;  ///< The computer's store, rather than the current user's.
    std::string name = "Root";  ///< Store name; `Root` holds the trusted root certification authorities.
  };

  /**
   * @brief Change where `trust()` adds the authority, such as to a store of its own for tests.
   *
   * @param store The store.
   */
  void set_trust_store(trust_store_t store);

  /**
   * @brief Tell whether this platform can add the authority to the computer's trusted roots.
   *
   * @return True on Windows.
   */
  bool trust_supported();

  /**
   * @brief Add an authority to this computer's trusted roots, so its browsers trust the Web UI, and remove any other
   * authority Sunshine added. Needs administrator rights, which the Sunshine service has.
   *
   * @param ca_pem Authority certificate PEM.
   * @return True when the authority is trusted afterwards.
   */
  bool trust(std::string_view ca_pem);

  /**
   * @brief Remove every authority Sunshine added to this computer's trusted roots.
   *
   * An authority the user added themselves is left in place.
   *
   * @return True when none is left.
   */
  bool untrust();

  /**
   * @brief Tell whether this computer trusts an authority, whoever added it.
   *
   * @param ca_pem Authority certificate PEM.
   * @return True when it is in the computer's trusted roots.
   */
  bool trusted(std::string_view ca_pem);
}  // namespace webui_cert
