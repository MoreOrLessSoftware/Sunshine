/**
 * @file tests/unit/test_webui_cert.cpp
 * @brief Test src/webui_cert.cpp
 */
// test includes
#include "../tests_common.h"

// standard includes
#include <algorithm>
#include <filesystem>

// local includes
#include <src/file_handler.h>
#include <src/webui_cert.h>

using webui_cert::result_e;

namespace {
  constexpr std::time_t DAY = 60 * 60 * 24;  ///< Seconds in a day.

  /**
   * @brief Fixture with a folder for certificate files.
   */
  class WebuiCertTest: public BaseTest {
  protected:
    void SetUp() override {
      BaseTest::SetUp();
      dir = std::filesystem::temp_directory_path() / "sunshine_test_webui_cert";  // NOSONAR(cpp:S5443): safe for tests
      std::filesystem::remove_all(dir);
      files = webui_cert::files_in(dir);
    }

    void TearDown() override {
      std::filesystem::remove_all(dir);
      BaseTest::TearDown();
    }

    static std::string read(const std::filesystem::path &file) {
      return file_handler::read_file(file.string().c_str());
    }

    std::filesystem::path dir;
    webui_cert::files_t files;
    webui_cert::identity_t identity = webui_cert::make_identity("PC", {"10.0.0.9", "fd00::9"});
    std::time_t now = std::time(nullptr);
  };
}  // namespace

TEST_F(WebuiCertTest, IdentityKeepsOnlyNamesItCanVouchFor) {
  const auto made = webui_cert::make_identity("My-PC.lan", {"10.0.0.9", "10.0.0.9", "172.20.1.1", "192.168.1.1", "100.64.0.1", "fd00::9", "8.8.8.8", "172.32.0.1", "2001:db8::1", "fe80::1", "127.0.1.1", "junk"});
  EXPECT_EQ(made.dns, (std::vector<std::string> {"my-pc", "my-pc.local", "localhost"}));
  EXPECT_EQ(made.addresses, (std::vector<std::string> {"127.0.0.1", "::1", "10.0.0.9", "172.20.1.1", "192.168.1.1", "100.64.0.1", "fd00::9"}));
  EXPECT_EQ(webui_cert::make_identity("bad_name", {}).dns, std::vector<std::string> {"localhost"});
}

TEST_F(WebuiCertTest, HostIdentityAlwaysCoversLoopback) {
  const auto host = webui_cert::host_identity();
  EXPECT_NE(std::ranges::find(host.dns, "localhost"), host.dns.end());
  EXPECT_NE(std::ranges::find(host.addresses, "127.0.0.1"), host.addresses.end());
}

TEST_F(WebuiCertTest, Origins) {
  EXPECT_EQ(webui_cert::origins({{"pc.local"}, {"10.0.0.9", "::1"}}, 47990), (std::vector<std::string> {"https://pc.local:47990", "https://10.0.0.9:47990", "https://[::1]:47990"}));
}

TEST_F(WebuiCertTest, MakesVerifiableCertificateOnce) {
  ASSERT_EQ(webui_cert::ensure(files, identity, now), result_e::new_authority);
  EXPECT_TRUE(webui_cert::usable(files.cert, files.pkey));
  EXPECT_FALSE(webui_cert::usable(files.cert, files.ca_pkey));
  EXPECT_FALSE(webui_cert::usable(files.cert, dir / "missing"));
  EXPECT_TRUE(webui_cert::verify_chain(read(files.cert), read(files.ca_cert), now));
  EXPECT_EQ(webui_cert::fingerprint(read(files.ca_cert)).size(), 95);

  const auto cert = read(files.cert);
  EXPECT_EQ(webui_cert::ensure(files, identity, now), result_e::unchanged);
  EXPECT_EQ(read(files.cert), cert);
}

TEST_F(WebuiCertTest, RenewalAndNewAddressKeepTheAuthority) {
  ASSERT_EQ(webui_cert::ensure(files, identity, now), result_e::new_authority);
  const auto ca = read(files.ca_cert);

  EXPECT_EQ(webui_cert::ensure(files, identity, now + 360 * DAY), result_e::unchanged);
  EXPECT_EQ(webui_cert::ensure(files, identity, now + 370 * DAY), result_e::issued);

  // An address that went away, such as while the network is down, needs no new certificate
  EXPECT_EQ(webui_cert::ensure(files, webui_cert::make_identity("pc", {}), now + 370 * DAY), result_e::unchanged);
  EXPECT_EQ(webui_cert::ensure(files, webui_cert::make_identity("pc", {"192.168.5.5"}), now + 370 * DAY), result_e::issued);
  EXPECT_EQ(read(files.ca_cert), ca);
}

TEST_F(WebuiCertTest, AuthorityIsReplacedWhenItCannotServe) {
  ASSERT_EQ(webui_cert::ensure(files, identity, now), result_e::new_authority);

  // Its name constraints do not allow another host name
  const auto other = webui_cert::make_identity("other", {});
  EXPECT_EQ(webui_cert::ensure(files, other, now), result_e::new_authority);
  // It would expire before a certificate it issues
  EXPECT_EQ(webui_cert::ensure(files, other, now + 3400 * DAY), result_e::new_authority);

  file_handler::write_file(files.ca_pkey.string().c_str(), "damaged");
  EXPECT_EQ(webui_cert::ensure(files, other, now + 3400 * DAY), result_e::new_authority);
}

TEST_F(WebuiCertTest, ReportsUnwritableFolder) {
  std::filesystem::create_directories(files.ca_pkey);
  EXPECT_EQ(webui_cert::ensure(files, identity, now), result_e::failed);
}

TEST_F(WebuiCertTest, RejectsJunkAndForeignAuthorities) {
  EXPECT_EQ(webui_cert::fingerprint("junk"), "");
  ASSERT_EQ(webui_cert::ensure(files, identity, now), result_e::new_authority);
  const auto other = webui_cert::files_in(dir / "other");
  ASSERT_EQ(webui_cert::ensure(other, identity, now), result_e::new_authority);
  EXPECT_FALSE(webui_cert::verify_chain(read(files.cert), read(other.ca_cert), now));
  EXPECT_FALSE(webui_cert::verify_chain("junk", read(other.ca_cert), now));
}

TEST_F(WebuiCertTest, StatusIsShared) {
  webui_cert::set_status({"pem", identity});
  EXPECT_EQ(webui_cert::status().ca_pem, "pem");
  EXPECT_EQ(webui_cert::status().identity.dns, identity.dns);
  webui_cert::set_status({});
}
