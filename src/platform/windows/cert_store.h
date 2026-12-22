/**
 * @file src/platform/windows/cert_store.h
 * @brief Declarations for adding certificates to a Windows certificate store, such as the computer's trusted roots.
 */
#pragma once

// standard includes
#include <cstdint>
#include <string>
#include <vector>

namespace platf::cert_store {
  /**
   * @brief A Windows system certificate store.
   */
  struct store_t {
    bool machine = true;  ///< The computer's store, rather than the current user's.
    std::wstring name = L"Root";  ///< Store name; `Root` holds the trusted root certification authorities.
  };

  /**
   * @brief Add a certificate to a store, marked with a friendly name, and remove other certificates with that mark.
   *
   * A copy of the certificate that is already in the store without the mark, such as one the user imported, is left
   * as it is.
   *
   * @param store The store, created when it doesn't exist.
   * @param der The certificate, DER encoded.
   * @param marker Friendly name that marks the certificates this code manages.
   * @return True when the certificate is in the store afterwards.
   */
  bool add_marked(const store_t &store, const std::vector<std::uint8_t> &der, const std::wstring &marker);

  /**
   * @brief Remove every certificate marked with a friendly name from a store.
   *
   * @param store The store.
   * @param marker Friendly name that marks the certificates to remove.
   * @return True when none is left, including when the store doesn't exist.
   */
  bool remove_marked(const store_t &store, const std::wstring &marker);

  /**
   * @brief Tell whether a store holds a certificate, marked or not.
   *
   * @param store The store.
   * @param der The certificate, DER encoded.
   * @return True when it is in the store.
   */
  bool contains(const store_t &store, const std::vector<std::uint8_t> &der);

  /**
   * @brief Delete a store and every certificate in it, such as one a test made.
   *
   * @param store The store.
   * @return True when it is gone, including when it didn't exist.
   */
  bool delete_store(const store_t &store);
}  // namespace platf::cert_store
