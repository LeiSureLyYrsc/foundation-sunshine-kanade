/** @file test_config_runtime.cpp
 * Standalone suite exercising the real config.cpp update paths.
 *
 * These tests mutate global config state and call config::parse, which other
 * aggregate-suite fixtures cannot tolerate, and the former death-test child
 * re-ran logging initialization against a log file the parent already held
 * (crashing with 0xC0000005 on CI). Running them in their own process keeps
 * the coverage without a subprocess or cross-suite state leakage.
 */
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "src/config.h"
#include "src/display_device/display_device.h"
#include "src/globals.h"
#include "src/platform/common.h"
#include "src/utility.h"
#ifdef __linux__
  #include <sys/xattr.h>
#endif

namespace {
  class temporary_clients_config_t {
  public:
    temporary_clients_config_t():
        original_path_(config::sunshine.config_file),
        original_clients_(config::get_clients_config()),
        original_kanade_enabled_(config::nvhttp.kanade_enabled),
        original_kanade_service_url_(config::nvhttp.kanade_service_url),
        path_(
          std::filesystem::temp_directory_path() /
          ("sunshine_clients_config_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".conf")
        ) {
      config::sunshine.config_file = path_.string();
      std::ofstream(path_, std::ios::binary | std::ios::trunc) << "sunshine_name = retained\n";
    }

    ~temporary_clients_config_t() {
      config::sunshine.config_file = original_path_;
      config::nvhttp.clients = original_clients_;
      config::nvhttp.kanade_enabled = original_kanade_enabled_;
      config::nvhttp.kanade_service_url = original_kanade_service_url_;
      std::error_code ignored;
      std::filesystem::remove(path_, ignored);
    }

    std::string
    read() const {
      std::ifstream file(path_, std::ios::binary);
      return {
        std::istreambuf_iterator<char>(file),
        std::istreambuf_iterator<char>()
      };
    }

    std::filesystem::path
    path() const { return path_; }

    int
    parse(std::vector<std::string> arguments) const {
      arguments.insert(arguments.begin(), "sunshine-config-test");
      // Keep startup file paths inside the fixture for every parse and reload.
      for (const auto name : { "pkey", "cert", "log_path", "file_state", "credentials_file", "file_apps" }) {
        arguments.emplace_back(std::string { name } + "=" + config::sunshine.config_file);
      }
      std::vector<char *> argv;
      for (auto &argument : arguments) argv.push_back(argument.data());
      argv.push_back(nullptr);
      return config::parse(static_cast<int>(argv.size()) - 1, argv.data());
    }

  private:
    std::string original_path_;
    std::string original_clients_;
    bool original_kanade_enabled_;
    std::string original_kanade_service_url_;
    std::filesystem::path path_;
  };
}  // namespace

TEST(ConfigRuntime, KanadeServiceUrlAcceptsExplicitHttpAndHttpsOrigins) {
  for (const auto *valid : {
         "https://kanade.example",
         "https://kanade.example:8443",
         "http://100.91.3.95:51020",
         "http://kanade.example",
         "https://Example.COM:443",
         "https://127.0.0.1",
         "https://[2001:db8::1]:443",
       }) {
    EXPECT_TRUE(config::is_valid_kanade_service_url(valid)) << valid;
  }
  for (const auto *invalid : {
         "",
         "100.91.3.95:51020",
         "HTTP://100.91.3.95:51020",
         "http://user@100.91.3.95:51020",
         "http://100.91.3.95:51020/",
         "HTTPS://kanade.example",
         "https://user@kanade.example",
         "https://user:password@kanade.example",
         "https://kanade.example/",
         "https://kanade.example/path",
         "https://kanade.example?query=1",
         "https://kanade.example#fragment",
         "https://kanade.example\\@evil.example",
         "https://kanade.example:",
         "https://kanade.example:0",
         "https://kanade.example:65536",
         "https://999.2.3.4",
         "https://kanade.example.",
         "https://example..com",
         "https://127.1",
         "https://0177.0.0.1",
         "https://0x7f000001",
         "https://[not-ipv6]",
         " https://kanade.example",
       }) {
    EXPECT_FALSE(config::is_valid_kanade_service_url(invalid)) << invalid;
  }
  constexpr char embedded_nul_url[] = "https://kanade.example\0.evil";
  EXPECT_FALSE(config::is_valid_kanade_service_url(std::string_view { embedded_nul_url, sizeof(embedded_nul_url) - 1 }));
}

#if defined(_WIN32) || defined(__linux__)
TEST(ConfigRuntime, ExplicitKanadeHttpOriginSurvivesSaveAndStartupParsing) {
  temporary_clients_config_t temporary_config;
  constexpr auto origin = "http://100.91.3.95:51020";
  ASSERT_TRUE(config::save_kanade_config(true, origin));
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("kanade_service_url"), origin);
  config::nvhttp.kanade_service_url.clear();
  config::nvhttp.kanade_enabled = false;
  ASSERT_EQ(temporary_config.parse({ config::sunshine.config_file }), 0);
  EXPECT_EQ(config::get_kanade_config().service_url, origin);
  EXPECT_TRUE(config::get_kanade_config().enabled);
}
#endif

TEST(ConfigRuntime, KanadeSaveRejectsAmbiguousMultilineQuoteEvenWithAValidList) {
  temporary_clients_config_t temporary_config;
  const std::string original =
    "banner = \"multiline\n"
    "kanade_enabled = true\n"
    "value\"\n"
    "apps = [\n"
    "  { name = \"literal\", kanade_service_url = https://inside.example },\n"
    "]\n"
    "sunshine_name = keep\n";
  std::ofstream(config::sunshine.config_file, std::ios::binary | std::ios::trunc) << original;
  EXPECT_FALSE(config::save_kanade_config(false, "https://external.example"));
  EXPECT_EQ(temporary_config.read(), original);
}

#if !defined(__APPLE__)
TEST(ConfigRuntime, KanadeSaveDoesNotTouchTargetLikeTextInsideMultilineValues) {
  temporary_clients_config_t temporary_config;
  const std::string original =
    "apps = [\n"
    "  { name = \"literal text\", kanade_enabled = true },\n"
    "  # kanade_service_url = https://comment.example\n"
    "]\n"
    "sunshine_name = sentinel\n";
  std::ofstream(config::sunshine.config_file, std::ios::binary | std::ios::trunc) << original;
  ASSERT_TRUE(config::save_kanade_config(false, "https://new.example"));
  const auto persisted = temporary_config.read();
  EXPECT_NE(persisted.find("kanade_enabled = true"), std::string::npos);
  EXPECT_NE(persisted.find("# kanade_service_url = https://comment.example"), std::string::npos);
  EXPECT_NE(persisted.find("sunshine_name = sentinel\n"), std::string::npos);
  const auto parsed = config::parse_config(persisted);
  EXPECT_EQ(parsed.at("kanade_enabled"), "false");
  EXPECT_EQ(parsed.at("kanade_service_url"), "https://new.example");
}
#endif

#if !defined(__APPLE__)
TEST(ConfigRuntime, KanadeSavePreservesAnEmptyAssignmentInlineComment) {
  temporary_clients_config_t temporary_config;
  std::ofstream(config::sunshine.config_file, std::ios::binary | std::ios::trunc)
    << "kanade_service_url = # retain empty URL comment\n";
  ASSERT_TRUE(config::save_kanade_config(false, "https://new.example"));
  const auto persisted = temporary_config.read();
  EXPECT_NE(persisted.find("kanade_service_url = https://new.example # retain empty URL comment\n"), std::string::npos);
  EXPECT_EQ(config::parse_config(persisted).at("kanade_service_url"), "https://new.example");
}
#endif


#if !defined(__APPLE__)
TEST(ConfigRuntime, KanadeSettingsAreProtectedFromGenericFullConfigReplacement) {
  temporary_clients_config_t temporary_config;
  std::ofstream(config::sunshine.config_file, std::ios::binary | std::ios::trunc)
    << "kanade_enabled = true\nkanade_service_url = https://trusted.example\nother_key = before\n";
  ASSERT_TRUE(config::save_kanade_config(true, "https://trusted.example"));
  EXPECT_TRUE(config::update_full_config({ { "sunshine_name", "replacement" } }));
  const auto persisted = config::parse_config(temporary_config.read());
  EXPECT_EQ(persisted.at("kanade_enabled"), "true");
  EXPECT_EQ(persisted.at("kanade_service_url"), "https://trusted.example");
}
#endif

TEST(ConfigRuntime, KanadeSaveFailsClosedOnDuplicateOrMalformedConfig) {
  temporary_clients_config_t temporary_config;
  for (const auto &contents : {
         std::string { "kanade_enabled = false\nkanade_enabled = true\n" },
         std::string { "kanade_service_url = https://one.example\nkanade_service_url = https://two.example\n" },
         std::string { "apps = [\nkanade_enabled = true\n" },
       }) {
    std::ofstream(config::sunshine.config_file, std::ios::binary | std::ios::trunc) << contents;
    EXPECT_FALSE(config::save_kanade_config(false, "https://new.example"));
    EXPECT_EQ(temporary_config.read(), contents);
    EXPECT_FALSE(config::nvhttp.kanade_enabled);
    EXPECT_TRUE(config::nvhttp.kanade_service_url.empty());
  }
}

#if !defined(__APPLE__)
TEST(ConfigRuntime, KanadeSaveFailsClosedOnAmbiguousQuotedMultilineValue) {
  temporary_clients_config_t temporary_config;
  const std::string original =
    "banner = \"a multiline\n"
    "kanade_enabled = true\n"
    "value\"\n";
  std::ofstream(config::sunshine.config_file, std::ios::binary | std::ios::trunc) << original;
  EXPECT_FALSE(config::save_kanade_config(false, "https://new.example"));
  EXPECT_EQ(temporary_config.read(), original);
}
#endif

#ifdef __linux__
TEST(ConfigRuntime, ExistingKanadeConfigWithUncopyableXattrFailsClosed) {
  temporary_clients_config_t temporary_config;
  const auto path = temporary_config.path();
  constexpr char attribute_name[] = "user.kanade_test";
  constexpr char attribute_value[] = "sentinel";
  const auto set_status = ::setxattr(path.c_str(), attribute_name, attribute_value, sizeof(attribute_value) - 1, 0);
  if (set_status != 0) GTEST_SKIP() << "user xattrs unavailable on test filesystem";
  const auto original = temporary_config.read();
  EXPECT_FALSE(config::save_kanade_config(false, "https://kanade.example"));
  EXPECT_EQ(temporary_config.read(), original);
  EXPECT_FALSE(config::nvhttp.kanade_enabled);
  EXPECT_TRUE(config::nvhttp.kanade_service_url.empty());
}
#endif

#if !defined(__APPLE__)
TEST(ConfigRuntime, KanadeSaveChangesOnlyItsAssignmentsAndPreservesComments) {
  temporary_clients_config_t temporary_config;
  const auto original =
    "# retain file header\n"
    "sunshine_name = keep-me # retain inline comment\n"
    "kanade_enabled = false # retain setting comment\n"
    "custom_sentinel = value # retain unknown key\n"
    "kanade_service_url = https://old.example # retain URL comment\n";
  std::ofstream(config::sunshine.config_file, std::ios::binary | std::ios::trunc) << original;

  ASSERT_TRUE(config::save_kanade_config(true, "https://kanade.example:8443"));
  const auto persisted = temporary_config.read();
  EXPECT_NE(persisted.find("# retain file header\n"), std::string::npos);
  EXPECT_NE(persisted.find("sunshine_name = keep-me # retain inline comment\n"), std::string::npos);
  EXPECT_NE(persisted.find("custom_sentinel = value # retain unknown key\n"), std::string::npos);
  EXPECT_NE(persisted.find("kanade_enabled = true # retain setting comment\n"), std::string::npos);
  EXPECT_NE(persisted.find("kanade_service_url = https://kanade.example:8443 # retain URL comment\n"), std::string::npos);
  EXPECT_TRUE(config::nvhttp.kanade_enabled);
  EXPECT_EQ(config::nvhttp.kanade_service_url, "https://kanade.example:8443");
  const auto reparsed = config::parse_config(persisted);
  EXPECT_EQ(reparsed.at("kanade_enabled"), "true");
  EXPECT_EQ(reparsed.at("kanade_service_url"), "https://kanade.example:8443");
  EXPECT_EQ(reparsed.at("custom_sentinel"), "value");

  ASSERT_TRUE(config::save_kanade_config(false, ""));
  const auto disabled = config::parse_config(temporary_config.read());
  EXPECT_EQ(disabled.at("kanade_enabled"), "false");
  EXPECT_FALSE(disabled.contains("kanade_service_url"));
  EXPECT_FALSE(config::nvhttp.kanade_enabled);
  EXPECT_TRUE(config::nvhttp.kanade_service_url.empty());
}
#endif

TEST(ConfigRuntime, KanadeSaveFailureDoesNotClaimSuccessOrCreatePartialFile) {
  temporary_clients_config_t temporary_config;
  const auto before = temporary_config.read();
  const auto missing_path = (temporary_config.path().parent_path() / (temporary_config.path().filename().string() + "-missing-parent") / "sunshine.conf").string();
  config::sunshine.config_file = missing_path;
  EXPECT_FALSE(config::save_kanade_config(true, "https://kanade.example"));
  EXPECT_FALSE(std::filesystem::exists(missing_path));
  EXPECT_FALSE(config::nvhttp.kanade_enabled);
  EXPECT_TRUE(config::nvhttp.kanade_service_url.empty());
  config::sunshine.config_file = temporary_config.path().string();
  const auto before_symlink = temporary_config.read();
  const auto symlink = temporary_config.path().string() + ".symlink";
  std::error_code symlink_error;
  std::filesystem::create_symlink(temporary_config.path(), symlink, symlink_error);
  if (!symlink_error) {
    auto cleanup_symlink = util::fail_guard([&] { std::error_code ignored; std::filesystem::remove(symlink, ignored); });
    config::sunshine.config_file = symlink;
    EXPECT_FALSE(config::save_kanade_config(true, "https://kanade.example"));
    config::sunshine.config_file = temporary_config.path().string();
    EXPECT_EQ(temporary_config.read(), before_symlink);
  }
  else {
    GTEST_SKIP() << "symlinks unavailable on this test filesystem";
  }
  const auto alias = temporary_config.path().string() + ".alias";
  std::error_code link_error;
  std::filesystem::create_hard_link(temporary_config.path(), alias, link_error);
  if (link_error) GTEST_SKIP() << "hard links unavailable on this test filesystem";
  auto cleanup_alias = util::fail_guard([&] { std::error_code ignored; std::filesystem::remove(alias, ignored); });
  EXPECT_FALSE(config::save_kanade_config(true, "https://kanade.example"));
  EXPECT_EQ(temporary_config.read(), before);
  EXPECT_FALSE(config::nvhttp.kanade_enabled);
  EXPECT_TRUE(config::nvhttp.kanade_service_url.empty());
}

#ifdef __linux__
TEST(ConfigRuntime, KanadeAtomicReplacePreservesConfigFileMode) {
  temporary_clients_config_t temporary_config;
  std::filesystem::permissions(
    temporary_config.path(),
    std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::group_read,
    std::filesystem::perm_options::replace);
  const auto expected = std::filesystem::status(temporary_config.path()).permissions();
  ASSERT_TRUE(config::save_kanade_config(false, "https://kanade.example"));
  EXPECT_EQ(std::filesystem::status(temporary_config.path()).permissions(), expected);
}
#endif

TEST(ConfigRuntime, VpeSwitchPersistsAndCanBeDisabledWithoutChangingOtherAmdSettings) {
  temporary_clients_config_t temporary_config;
  const auto original_amd = config::video.amd;
  struct restore_t {
    decltype(config::video.amd) value;
    ~restore_t() { config::video.amd = value; }
  } restore { original_amd };
  config::video.amd.amd_vpe = false;
  ASSERT_TRUE(config::update_config({ { "amd_vpe", "enabled" } }));
  ASSERT_EQ(temporary_config.parse({ config::sunshine.config_file }), 0);
  EXPECT_TRUE(config::video.amd.amd_vpe);
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("amd_vpe"), "enabled");
  EXPECT_EQ(config::video.amd.amd_avcodec_compat, original_amd.amd_avcodec_compat);
  ASSERT_TRUE(config::update_config({ { "sunshine_name", "vpe-persist" } }));
  EXPECT_TRUE(config::video.amd.amd_vpe);
  ASSERT_TRUE(config::update_config({ { "amd_vpe", "disabled" } }));
  ASSERT_EQ(temporary_config.parse({ config::sunshine.config_file }), 0);
  EXPECT_FALSE(config::video.amd.amd_vpe);
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("amd_vpe"), "disabled");
}

TEST(ConfigRuntime, CalibrationSaveKeepsClientsFromFullAndPartialSettingsUpdates) {
  temporary_clients_config_t temporary_config;
  ASSERT_TRUE(config::save_clients_config(R"([{"uuid":"client-1","name":"old"}])"));
  const nlohmann::json calibration {
    { "version", 1 }, { "userSid", "user" }, { "vddId", "vdd-client-1" },
    { "profileName", "client.icc" }, { "sha256", std::string(64, 'a') }
  };
  // Settings saves must never honor a binding submitted by the client side.
  const nlohmann::json fake_binding {
    { "version", 1 }, { "userSid", "attacker" }, { "vddId", "vdd-client-1" },
    { "profileName", "evil.icc" }, { "sha256", std::string(64, 'f') }
  };
  for (const bool full : { true, false }) {
    SCOPED_TRACE(full ? "full settings" : "partial settings");
    const auto name = full ? "full" : "partial";
    const auto requested = nlohmann::json::array({ {
      { "uuid", "client-1" }, { "name", name }, { "hdrCalibration", fake_binding },
      { "touch", { { "enabled", full } } },
    }, nullptr }).dump();
    const std::map<std::string, std::string> updates { { "clients", requested }, { "gamepad", config::input.gamepad } };
    ASSERT_TRUE(full ? config::update_full_config(updates) : config::update_config(updates));
    EXPECT_EQ(nlohmann::json::parse(config::get_clients_config())[0]["name"], name);
    const auto runtime_clients = nlohmann::json::parse(config::get_clients_config());
    if (full) {
      // The fixture starts with no saved binding: the submitted one must be dropped.
      EXPECT_FALSE(runtime_clients[0].contains("hdrCalibration"));
    }
    else {
      // The saved binding survives while the resubmitted fake stays out.
      EXPECT_EQ(runtime_clients[0]["hdrCalibration"], calibration);
    }
    ASSERT_TRUE(config::save_client_hdr_calibration("client-1", calibration));
    const auto persisted = nlohmann::json::parse(config::parse_config(temporary_config.read()).at("clients"));
    EXPECT_EQ(persisted[0]["name"], name);
    EXPECT_EQ(persisted[0]["touch"]["enabled"], full);
    EXPECT_EQ(persisted[0]["hdrCalibration"], calibration);
    EXPECT_TRUE(persisted[1].is_null());
  }
}

TEST(ConfigRuntime, UnrelatedUpdatesPreserveTheRuntimeCommandLineOverride) {
  temporary_clients_config_t temporary_config;
  ASSERT_TRUE(config::save_clients_config(R"([{"uuid":"client-2","name":"kept"}])"));
  const auto saved_clients = config::get_clients_config();
  ASSERT_EQ(temporary_config.parse({ "clients=[]" }), 0);
  ASSERT_EQ(config::get_clients_config(), "[]");
  for (int attempt = 0; attempt < 2; ++attempt) {
    ASSERT_TRUE(config::update_config({ { "sunshine_name", "retained" } }));
    EXPECT_EQ(config::get_clients_config(), "[]");
    const auto effective = config::get_effective_config_snapshot();
    ASSERT_TRUE(effective);
    EXPECT_EQ(effective->at("clients"), "[]");
  }
  ASSERT_TRUE(config::update_full_config({ { "sunshine_name", "retained" }, { "gamepad", config::input.gamepad } }));
  EXPECT_EQ(config::get_clients_config(), "[]");
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("clients"), saved_clients);
  // Reload without the clients command-line override.
  ASSERT_EQ(temporary_config.parse({}), 0);
  ASSERT_EQ(config::get_clients_config(), saved_clients);
  ASSERT_TRUE(config::update_full_config({ { "clients", "[]" }, { "gamepad", config::input.gamepad } }));
  EXPECT_EQ(config::get_clients_config(), "[]");
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("clients"), "[]");
}

TEST(ConfigRuntime, ExplicitClientDeletionClearsTheRuntimeList) {
  temporary_clients_config_t temporary_config;
  ASSERT_TRUE(config::save_clients_config(R"([{"uuid":"client-3","name":"gone"}])"));
  // update_config treats empty/null as an explicit deletion: file key gone, runtime reset.
  ASSERT_TRUE(config::update_config({ { "clients", "" } }));
  EXPECT_EQ(config::get_clients_config(), "[]");
  EXPECT_FALSE(config::parse_config(temporary_config.read()).contains("clients"));
  // A full-settings save that only omits clients must NOT reset the runtime value.
  ASSERT_TRUE(config::update_full_config({ { "sunshine_name", "retained" }, { "clients", "" }, { "gamepad", config::input.gamepad } }));
  EXPECT_EQ(config::get_clients_config(), "[]");
  // A later calibration save starts from the cleared list instead of resurrecting it.
  ASSERT_TRUE(config::save_client_hdr_calibration("client-3", nlohmann::json {
    { "version", 1 }, { "userSid", "user" }, { "vddId", "vdd-client-3" },
    { "profileName", "client.icc" }, { "sha256", std::string(64, 'a') }
  }));
  const auto persisted = nlohmann::json::parse(config::parse_config(temporary_config.read()).at("clients"));
  ASSERT_EQ(persisted.size(), 1);
  EXPECT_EQ(persisted[0]["uuid"], "client-3");
  EXPECT_FALSE(persisted[0].contains("name"));
  EXPECT_TRUE(persisted[0].contains("hdrCalibration"));
}

TEST(ConfigRuntime, CommandLineOverrideKeepsSavedClientBindings) {
  temporary_clients_config_t temporary_config;
  ASSERT_TRUE(config::save_clients_config(R"([{"uuid":"client-5","name":"old"}])"));
  const nlohmann::json calibration {
    { "version", 1 }, { "userSid", "user" }, { "vddId", "vdd-client-5" },
    { "profileName", "client.icc" }, { "sha256", std::string(64, 'a') }
  };
  ASSERT_EQ(temporary_config.parse({ R"(clients=[{"uuid":"client-5","name":"override"}])" }), 0);
  ASSERT_EQ(config::get_clients_config(), R"([{"uuid":"client-5","name":"override"}])");
  ASSERT_TRUE(config::save_client_hdr_calibration("client-5", calibration));
  // A sync under the override must keep the saved binding while the override's
  // own client fields win.
  ASSERT_TRUE(config::update_config({ { "clients", R"([{"uuid":"client-5","name":"saved"}])" } }));
  const auto runtime_clients = nlohmann::json::parse(config::get_clients_config());
  EXPECT_EQ(runtime_clients[0]["name"], "override");
  EXPECT_EQ(runtime_clients[0]["hdrCalibration"], calibration);
  const auto persisted = nlohmann::json::parse(config::parse_config(temporary_config.read()).at("clients"));
  EXPECT_EQ(persisted[0]["name"], "saved");
  EXPECT_EQ(persisted[0]["hdrCalibration"], calibration);
  // Reload without the override: the saved list wins again.
  ASSERT_EQ(temporary_config.parse({}), 0);
  const auto reloaded = nlohmann::json::parse(config::get_clients_config());
  EXPECT_EQ(reloaded[0]["name"], "saved");
  EXPECT_EQ(reloaded[0]["hdrCalibration"], calibration);
}

TEST(ConfigRuntime, EmptyClientsInFullSettingsAreTreatedAsOmitted) {
  temporary_clients_config_t temporary_config;
  ASSERT_TRUE(config::save_clients_config(R"([{"uuid":"client-6","name":"kept"}])"));
  const auto saved = config::get_clients_config();
  // An empty or "null" clients value in a full save keeps the saved list on
  // disk and at runtime; it must not tear the two apart across a restart.
  ASSERT_TRUE(config::update_full_config({ { "sunshine_name", "retained" }, { "clients", "" }, { "gamepad", config::input.gamepad } }));
  EXPECT_EQ(config::get_clients_config(), saved);
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("clients"), saved);
  ASSERT_TRUE(config::update_full_config({ { "sunshine_name", "retained" }, { "clients", "null" }, { "gamepad", config::input.gamepad } }));
  EXPECT_EQ(config::get_clients_config(), saved);
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("clients"), saved);
  // An explicit empty array still clears file and runtime.
  ASSERT_TRUE(config::update_full_config({ { "clients", "[]" }, { "gamepad", config::input.gamepad } }));
  EXPECT_EQ(config::get_clients_config(), "[]");
  EXPECT_EQ(config::parse_config(temporary_config.read()).at("clients"), "[]");
}

TEST(ConfigRuntime, CalibrationSaveUnderOverrideKeepsThePersistedList) {
  temporary_clients_config_t temporary_config;
  ASSERT_TRUE(config::save_clients_config(R"([{"uuid":"client-7","name":"a"},{"uuid":"client-8","name":"b"}])"));
  const nlohmann::json calibration7 {
    { "version", 1 }, { "userSid", "user" }, { "vddId", "vdd-client-7" },
    { "profileName", "seven.icc" }, { "sha256", std::string(64, 'a') }
  };
  const nlohmann::json calibration8 {
    { "version", 1 }, { "userSid", "user" }, { "vddId", "vdd-client-8" },
    { "profileName", "eight.icc" }, { "sha256", std::string(64, 'b') }
  };
  ASSERT_TRUE(config::save_client_hdr_calibration("client-8", calibration8));
  ASSERT_EQ(temporary_config.parse({ R"(clients=[{"uuid":"client-7","name":"override"}])" }), 0);
  ASSERT_TRUE(config::save_client_hdr_calibration("client-7", calibration7));
  // The persisted list keeps both clients and both bindings.
  const auto persisted = nlohmann::json::parse(config::parse_config(temporary_config.read()).at("clients"));
  ASSERT_EQ(persisted.size(), 2);
  EXPECT_EQ(persisted[0]["name"], "a");
  EXPECT_EQ(persisted[0]["hdrCalibration"], calibration7);
  EXPECT_EQ(persisted[1]["name"], "b");
  EXPECT_EQ(persisted[1]["hdrCalibration"], calibration8);
  // The runtime keeps the override's shape with the fresh binding carried over.
  const auto runtime = nlohmann::json::parse(config::get_clients_config());
  ASSERT_EQ(runtime.size(), 1);
  EXPECT_EQ(runtime[0]["name"], "override");
  EXPECT_EQ(runtime[0]["hdrCalibration"], calibration7);
  // Reload without the override.
  ASSERT_EQ(temporary_config.parse({}), 0);
  EXPECT_EQ(nlohmann::json::parse(config::get_clients_config()), persisted);
}
