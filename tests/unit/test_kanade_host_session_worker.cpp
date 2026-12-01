#include "src/kanade/host_session_worker.h"
#include <gtest/gtest.h>
#include <deque>

using namespace kanade::host_connector;
using E = win::Endpoint;
using json = nlohmann::json;
namespace {
  struct Fixture {
    std::uint64_t clock=1000, authorized=0,renewed=0;
    int accepts=0,closes=0,published=0,launches=0,stops=0;
    bool lost=false,both=false;
    const std::string s="00000000-0000-4000-8000-000000000001",h="00000000-0000-4000-8000-000000000002",
       c="00000000-0000-4000-8000-000000000003",g="00000000-0000-4000-8000-000000000004",h_id="00000000-0000-4000-8000-000000000005";
    const std::string key=std::string(43,'A')+'=';
    std::deque<json> events;
    json contents(std::string state) const {
      return {{"id",s},{"grant_id",g},{"host_id",h_id},{"client_installation_id",c},{"host_installation_id",h},
              {"client_key_version",1},{"host_key_version",1},{"closed_at",nullptr},{"state",state},{"lease_until",1000090}};
    }
    HostSessionWorker::IO functions() {
      HostSessionWorker::IO io;
      io.request=[this](E e,const json &body,const std::string &id)->json {
        if(e!=E::current_session) EXPECT_EQ(id,s);
        json r={{"role","host"},{"session",contents("active")},{"server_time",1000000},{"activation",{{"host",{{"activated",true}}},{"client",{{"activated",both}}},{"both_activated",both}}}};
        switch(e){
          case E::current_session:r["session"]=contents("offered");return r;
          case E::accept_session:++accepts;if(lost)throw std::runtime_error("lost");r["ticket"]="test-ticket";return r;
          case E::close_session:++closes;return r;
          case E::transport_endpoint_post:++published;EXPECT_EQ(body.at("address"),"100.78.2.2");EXPECT_EQ(body.at("port"),50111); return {{"peer",nullptr}};
          case E::transport_endpoint_get:return {{"peer",{{"installation_id",c},{"key_version",1},{"address","100.78.2.3"},{"port",54321},{"public_key",key},{"host_app_version",nullptr}}}};
          case E::activate_session: EXPECT_EQ(body.at("channel_binding"),std::string(43,'A'));EXPECT_EQ(body.at("proof"),"proof");return r;
          case E::read_session:case E::renew_session:return r;
          default:throw std::runtime_error("unexpected");
        }
      };
      io.local_endpoint=[]{return "100.78.2.2:50111";};io.clock=[this]{return clock;};
      io.start=[this](const auto &sid,const auto &local,const auto &peer,const auto &pk){++launches;EXPECT_EQ(sid,s);EXPECT_EQ(local,"100.78.2.2:50111");EXPECT_EQ(peer,"100.78.2.3:54321");EXPECT_EQ(pk,key);};
      io.poll=[this]() -> std::optional<json> {if(events.empty())return {};auto v=events.front();events.pop_front();return v;};
      io.sign=[this](const std::string &msg){std::string prefix="kanade.session-activation.v1\n";EXPECT_EQ(msg.substr(0,prefix.size()),prefix);auto body=json::parse(msg.substr(prefix.size()));EXPECT_EQ(body.at("channel_binding"),std::string(64,'0'));EXPECT_EQ(body.at("role"),"host");EXPECT_EQ(body.at("client_installation_id"),c);EXPECT_EQ(body.at("host_installation_id"),h);return "proof";};
      io.authorize=[this](auto d){authorized=d;};io.renew=[this](auto d){renewed=d;};io.stop=[this]{++stops;}; return io;
    }
  };
}

TEST(KanadeHostSessionWorker, PublishesRealCandidateAndWaitsForBothPartiesBeforeForwarding) {
  Fixture f;HostSessionWorker w(f.functions(),f.h,f.h_id,"7.1.431.-1");w.tick();w.tick();
  ASSERT_EQ(f.published,1);ASSERT_EQ(f.launches,1);ASSERT_EQ(f.accepts,1);
  f.events={json{{"type","prepared"}},json{{"type","channel"},{"exporter",f.key}}};w.tick();w.tick();
  ASSERT_EQ(f.authorized,0u);f.both=true;f.clock+=1000;w.tick();EXPECT_GT(f.authorized,f.clock);EXPECT_FALSE(w.ready());
  f.events={json{{"type","ready"}}};w.tick();EXPECT_TRUE(w.ready());f.clock+=26000;w.tick();EXPECT_GT(f.renewed,f.authorized);
  f.clock=f.renewed+1;EXPECT_ANY_THROW(w.tick());EXPECT_FALSE(w.busy());EXPECT_EQ(f.closes,1);
}

TEST(KanadeHostSessionWorker, LostAcceptanceDoesNotTriggerASecondMutationForSameOffer) {
  Fixture f; f.lost=true;HostSessionWorker w(f.functions(),f.h,f.h_id,"7.1.431.-1");EXPECT_ANY_THROW(w.tick());f.clock+=3000;w.tick();
  EXPECT_EQ(f.accepts,1);EXPECT_EQ(f.launches,0);EXPECT_EQ(f.published,0);
}
