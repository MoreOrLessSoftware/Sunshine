/**
 * @file src/platform/windows/cert_store.cpp
 * @brief Definitions for adding certificates to a Windows certificate store.
 */
// standard includes
#include <memory>

// platform includes
#include <windows.h>

// needs windows.h first
#include <wincrypt.h>

// local includes
#include "cert_store.h"

namespace platf::cert_store {
  namespace {
    /**
     * @brief Closes a certificate store.
     */
    struct store_closer_t {
      /**
       * @brief Close the store.
       *
       * @param store The store.
       */
      void operator()(void *store) const {
        CertCloseStore(store, 0);
      }
    };

    /**
     * @brief Frees a certificate context.
     */
    struct context_freer_t {
      /**
       * @brief Free the context.
       *
       * @param context The context.
       */
      void operator()(PCCERT_CONTEXT context) const {
        CertFreeCertificateContext(context);
      }
    };

    using store_ptr_t = std::unique_ptr<void, store_closer_t>;  ///< An open certificate store.
    using context_ptr_t = std::unique_ptr<const CERT_CONTEXT, context_freer_t>;  ///< A certificate context.

    /**
     * @brief Open a system store.
     *
     * @param store The store.
     * @param create Whether to create it when it doesn't exist.
     * @return The open store, or null.
     */
    store_ptr_t open(const store_t &store, bool create) {
      DWORD flags = store.machine ? CERT_SYSTEM_STORE_LOCAL_MACHINE : CERT_SYSTEM_STORE_CURRENT_USER;
      if (!create) {
        flags |= CERT_STORE_OPEN_EXISTING_FLAG;
      }
      return store_ptr_t {CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, flags, store.name.c_str())};
    }

    /**
     * @brief Read a certificate from its DER encoding.
     *
     * @param der The certificate.
     * @return The certificate, or null when it isn't one.
     */
    context_ptr_t parse(const std::vector<std::uint8_t> &der) {
      return context_ptr_t {CertCreateCertificateContext(X509_ASN_ENCODING, der.data(), static_cast<DWORD>(der.size()))};
    }

    /**
     * @brief Read a certificate's friendly name.
     *
     * @param context The certificate.
     * @return The friendly name, or empty when it has none.
     */
    std::wstring friendly_name(PCCERT_CONTEXT context) {
      DWORD size = 0;
      if (!CertGetCertificateContextProperty(context, CERT_FRIENDLY_NAME_PROP_ID, nullptr, &size) || size < sizeof(wchar_t)) {
        return {};
      }
      std::wstring name(size / sizeof(wchar_t), L'\0');
      if (!CertGetCertificateContextProperty(context, CERT_FRIENDLY_NAME_PROP_ID, name.data(), &size)) {
        return {};
      }
      name.resize(wcsnlen(name.c_str(), name.size()));
      return name;
    }

    /**
     * @brief Remove the marked certificates from an open store.
     *
     * @param store The open store.
     * @param marker Friendly name of the certificates to remove.
     * @param keep A certificate to leave in place, or null.
     * @return True when all of them were removed.
     */
    bool remove_marked_from(HCERTSTORE store, const std::wstring &marker, PCCERT_CONTEXT keep) {
      bool removed_all = true;
      PCCERT_CONTEXT context = nullptr;
      while ((context = CertEnumCertificatesInStore(store, context)) != nullptr) {
        if (friendly_name(context) != marker || (keep && CertCompareCertificate(X509_ASN_ENCODING, context->pCertInfo, keep->pCertInfo))) {
          continue;
        }
        // Deleting frees the context it is given, and the enumeration goes on from the original
        if (!CertDeleteCertificateFromStore(CertDuplicateCertificateContext(context))) {
          removed_all = false;
        }
      }
      return removed_all;
    }
  }  // namespace

  bool add_marked(const store_t &store, const std::vector<std::uint8_t> &der, const std::wstring &marker) {
    const auto cert = parse(der);
    const auto opened = open(store, true);
    if (!cert || !opened) {
      return false;
    }

    remove_marked_from(opened.get(), marker, cert.get());
    if (context_ptr_t existing {CertFindCertificateInStore(opened.get(), X509_ASN_ENCODING, 0, CERT_FIND_EXISTING, cert.get(), nullptr)}) {
      return true;
    }

    PCCERT_CONTEXT added_raw = nullptr;
    if (!CertAddCertificateContextToStore(opened.get(), cert.get(), CERT_STORE_ADD_NEW, &added_raw)) {
      return false;
    }
    const context_ptr_t added {added_raw};
    CRYPT_DATA_BLOB name {static_cast<DWORD>((marker.size() + 1) * sizeof(wchar_t)), reinterpret_cast<BYTE *>(const_cast<wchar_t *>(marker.c_str()))};
    if (!CertSetCertificateContextProperty(added.get(), CERT_FRIENDLY_NAME_PROP_ID, 0, &name)) {
      // Without the mark it could never be removed again
      CertDeleteCertificateFromStore(CertDuplicateCertificateContext(added.get()));
      return false;
    }
    return true;
  }

  bool remove_marked(const store_t &store, const std::wstring &marker) {
    const auto opened = open(store, false);
    return !opened || remove_marked_from(opened.get(), marker, nullptr);
  }

  bool contains(const store_t &store, const std::vector<std::uint8_t> &der) {
    const auto cert = parse(der);
    const auto opened = open(store, false);
    if (!cert || !opened) {
      return false;
    }
    return context_ptr_t {CertFindCertificateInStore(opened.get(), X509_ASN_ENCODING, 0, CERT_FIND_EXISTING, cert.get(), nullptr)} != nullptr;
  }

  bool delete_store(const store_t &store) {
    const DWORD location = store.machine ? CERT_SYSTEM_STORE_LOCAL_MACHINE : CERT_SYSTEM_STORE_CURRENT_USER;
    return CertUnregisterSystemStore(store.name.c_str(), location | CERT_STORE_DELETE_FLAG) || GetLastError() == ERROR_FILE_NOT_FOUND;
  }
}  // namespace platf::cert_store
