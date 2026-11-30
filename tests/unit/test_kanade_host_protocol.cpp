#include "src/kanade/host_protocol.h"

#include <gtest/gtest.h>

namespace protocol = kanade::host_connector::protocol;

TEST(KanadeHostProtocol, GrantSignsExactBytesWithoutTrailingNewline) {
  EXPECT_EQ(protocol::grant_message("Some-code_9", "KEY="), "kanade.device.grant.v1\nSome-code_9\nKEY=");
}

TEST(KanadeHostProtocol, DeviceLoginIsCanonicalAndHostScoped) {
  EXPECT_EQ(protocol::login_message("challenge", "nonce", 2000000000, "installation", "user"),
            R"({"aud":"kanade","challenge_id":"challenge","expires_at":2000000000,"installation_id":"installation","nonce":"nonce","role":"host","type":"kanade.device.login","user_id":"user","v":1})");
}

TEST(KanadeHostProtocol, DecisionBindsTargetHostAndInstallation) {
  EXPECT_EQ(protocol::decision_message("request", "nonce", 2000000000, "host-installation", "host", "approve"),
            R"({"aud":"kanade","decision":"approve","expires_at":2000000000,"host_id":"host","installation_id":"host-installation","nonce":"nonce","request_id":"request","type":"kanade.pair.decision","v":1})");
  EXPECT_NE(protocol::decision_message("request", "nonce", 2000000000, "host-installation", "host", "approve"),
            protocol::decision_message("request", "nonce", 2000000000, "host-installation", "host", "deny"));
}

TEST(KanadeHostProtocol, SegmentsCannotEscapeFixedPathsOrInjectHeaders) {
  EXPECT_TRUE(protocol::segment("abc-123_AB"));
  EXPECT_FALSE(protocol::segment(""));
  EXPECT_FALSE(protocol::segment("../other"));
  EXPECT_FALSE(protocol::segment("other%2Fhost"));
  EXPECT_FALSE(protocol::segment("other?x=y"));
  EXPECT_FALSE(protocol::segment("a\r\nHeader: x"));
  EXPECT_FALSE(protocol::segment(std::string(65, 'a')));
}
