#include <gtest/gtest.h>

#include "src/tray/webui_port.h"

TEST(WebUiPort, UsesConfiguredBasePortAndHttpsOffset) {
  EXPECT_EQ(tray_webui_port::from_config_text("port = 48000\n"), 48001);
  EXPECT_EQ(tray_webui_port::from_config_text("port=\"48000\" # quoted\n"), 48001);
}

TEST(WebUiPort, HandlesHexadecimalCoreConfiguration) {
  EXPECT_EQ(tray_webui_port::from_config_text("# comment\nport = 0xbb80\n"), 48001);
}

TEST(WebUiPort, UsesTheCoreDefaultWhenConfigIsMissingOrInvalid) {
  EXPECT_EQ(tray_webui_port::from_config_text("username=admin\n"), 47990);
  EXPECT_EQ(tray_webui_port::from_config_text("port=65515\n"), 47990);
  EXPECT_EQ(tray_webui_port::from_config_text("port=not-a-port\n"), 47990);
  EXPECT_EQ(tray_webui_port::from_config_text("port=1018\n"), 47990);
}

TEST(WebUiPort, RejectsPartialAndOverflowingIntegers) {
  EXPECT_FALSE(tray_webui_port::parse_base_port("48000junk"));
  EXPECT_FALSE(tray_webui_port::parse_base_port("999999999999999999999"));
  EXPECT_EQ(tray_webui_port::parse_https_port("48001"), 48001);
  EXPECT_FALSE(tray_webui_port::parse_https_port("48001junk"));
  EXPECT_FALSE(tray_webui_port::parse_https_port("65516"));
}
