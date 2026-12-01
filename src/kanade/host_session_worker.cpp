#include "host_session_worker.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>
#include <utility>

namespace kanade::host_connector {
  namespace {
    using json = nlohmann::json;
    using E = win::Endpoint;
    void need(bool condition) { if (!condition) throw std::runtime_error("transport_session_invalid"); }
    bool uuid(const std::string &s) {
      if (s.size()!=36 || s[14]!='4' || std::string_view("89ab").find(s[19])==std::string_view::npos) return false;
      for (size_t i=0; i<s.size(); ++i) {
        if (i==8 || i==13 || i==18 || i==23) { if (s[i]!='-') return false; }
        else if (std::string_view("0123456789abcdef").find(s[i])==std::string_view::npos) return false;
      }
      return true;
    }
    std::string field(const json &j, const char *k) { return j.at(k).get<std::string>(); }
    std::int64_t number(const json &j, const char *k) {
      const auto &v=j.at(k); need(v.is_number_integer() && v>=0 && v<=4102444800LL); return v.get<std::int64_t>();
    }
    std::uint32_t decimal(std::string_view s, unsigned hi) {
      unsigned result=0; auto [end,err]=std::from_chars(s.data(),s.data()+s.size(),result);
      need(err==std::errc() && end==s.data()+s.size() && result<=hi && (s.size()==1 || s.front()!='0'));
      return result;
    }
    void private_address(std::string_view s) {
      std::array<unsigned,4> a{};
      for (unsigned i=0;i<4;++i) {
        auto dot=s.find('.'); need((i==3)==(dot==s.npos)); a[i]=decimal(s.substr(0,dot),255);
        if (i<3) s.remove_prefix(dot+1);
      }
      need(a[0]==10 || (a[0]==172 && a[1]>=16 && a[1]<=31) || (a[0]==192 && a[1]==168) || (a[0]==100 && a[1]>=64 && a[1]<=127));
    }
    std::string hex(const unsigned char *p,size_t size) {
      std::string s; s.reserve(size*2); for (size_t i=0;i<size;++i) {s+="0123456789abcdef"[p[i]>>4]; s+="0123456789abcdef"[p[i]&15];} return s;
    }
    std::string hex32(const std::string &b64) {
      need(b64.size()==44 && b64.back()=='='); std::array<unsigned char, 36> raw{}; std::array<unsigned char, 46> check{};
      need(EVP_DecodeBlock(raw.data(),reinterpret_cast<const unsigned char*>(b64.data()),44)==33);
      need(EVP_EncodeBlock(check.data(),raw.data(),32)==44 && b64.compare(0,44,reinterpret_cast<const char*>(check.data()),44)==0);
      return hex(raw.data(),32);
    }
    void wipe(std::string &s) {OPENSSL_cleanse(s.data(),s.size());s.clear();}
  }

  HostSessionWorker::HostSessionWorker(IO functions,std::string installation,std::string host,std::string app_version):
      own(std::move(installation)),host_id(std::move(host)),version(std::move(app_version)),io(std::move(functions)) {}
  HostSessionWorker::~HostSessionWorker() { cancel(false); }
  void HostSessionWorker::cancel(bool notify) {
    io.stop(); const auto closing=std::exchange(sid,{}); stage=Stage::idle; deadline=sent_deadline=0; wipe(ticket);
    if (notify && !closing.empty()) {try { io.request(E::close_session,json::object(),closing); } catch (...) {} }
  }
  void HostSessionWorker::check_scope(const json &s) const {
    need(s.at("id")==sid && s.at("grant_id")==grant && s.at("host_id")==host_id &&
         s.at("host_installation_id")==own && s.at("client_installation_id")==client &&
         number(s,"host_key_version")==host_kv && number(s,"client_key_version")==client_kv &&
         s.at("state")=="active" && s.at("closed_at").is_null());
  }
  void HostSessionWorker::observe_lease(const json &r,std::uint64_t started) {
    const auto &s=r.at("session");check_scope(s);
    const auto remaining=number(s,"lease_until")-number(r,"server_time"); need(remaining>0 && remaining<=90);
    const auto observed=started+static_cast<std::uint64_t>(remaining)*1000;
    need(io.clock()<observed); deadline=observed;
  }
  void HostSessionWorker::check_activation(const json &r) {
    const auto &a=r.at("activation");need(a.at("host").at("activated")==true);
    if (a.at("both_activated")==true) {
      need(a.at("client").at("activated")==true && io.clock()<deadline);
      io.authorize(deadline); sent_deadline=deadline; stage=Stage::ready_frame;
    }
  }
  void HostSessionWorker::tick() {
    try { step(); } catch (...) {cancel(true); throw;}
  }
  void HostSessionWorker::step() {
    const auto now=io.clock();
    if (stage==Stage::idle) {
      if (now<next_check) return;
      next_check=now+2000;
      auto r=io.request(E::current_session,json::object(),{});
      const auto &s=r.at("session"); if (s.is_null()) {last_attempt.clear();return;}
      if (r.at("role")!="host" || s.at("state")!="offered") return;
      auto fresh=field(s,"id"); if (fresh==last_attempt) return;
      need(uuid(fresh) && field(s,"host_id")==host_id && field(s,"host_installation_id")==own);
      client=field(s,"client_installation_id");grant=field(s,"grant_id");host_kv=number(s,"host_key_version");client_kv=number(s,"client_key_version");
      need(uuid(host_id)&&uuid(own)&&uuid(client)&&uuid(grant)&&client!=own&&host_kv>0&&client_kv>0);
      local=io.local_endpoint();const auto sep=local.find(':');need(sep!=local.npos);private_address(local.substr(0,sep));
      const auto port=decimal(local.substr(sep+1),65535);need(port>=49152);
      sid=last_attempt=fresh;
      auto start=io.clock(); auto accepted=io.request(E::accept_session,json::object(),sid);
      observe_lease(accepted,start);need(accepted.at("role")=="host");ticket=field(accepted,"ticket");
      need(!ticket.empty() && ticket.size()<=256);wipe(accepted.at("ticket").get_ref<std::string&>());
      io.request(E::transport_endpoint_post,{{"address",local.substr(0,sep)},{"port",port},{"host_app_version",version}},sid);
      stage=Stage::peer;next_check=0;return;
    }
    need(now<deadline);
    if (stage==Stage::peer) {
      if(now<next_check)return;
      next_check=now+500;
      auto p=io.request(E::transport_endpoint_get,json::object(),sid).at("peer"); if(p.is_null())return;
      need(p.at("installation_id")==client && number(p,"key_version")==client_kv && p.at("host_app_version").is_null());
      auto addr=field(p,"address");private_address(addr); auto port=number(p,"port");need(port>=49152&&port<=65535&&addr!=local.substr(0,local.find(':')));
      auto key=field(p,"public_key");(void)hex32(key);
      io.start(sid,local,addr+":"+std::to_string(port),key); stage=Stage::channel;return;
    }
    auto msg=io.poll();
    if(msg) {
      if(msg->at("type")=="prepared") { need(stage==Stage::channel);return; }
      if(msg->at("type")=="channel") {
        need(stage==Stage::channel); auto binding=field(*msg,"exporter"); auto raw_hex=hex32(binding);
        unsigned char token_hash[EVP_MAX_MD_SIZE];unsigned len=0;
        need(EVP_Digest(ticket.data(),ticket.size(),token_hash,&len,EVP_sha256(),nullptr)==1 && len==32);
        json proof_body={{"channel_binding",raw_hex},{"client_installation_id",client},{"client_key_version",client_kv},{"host_installation_id",own},{"host_key_version",host_kv},{"role","host"},{"session_id",sid},{"ticket_sha256",hex(token_hash,len)},{"version",1}};
        auto proof=io.sign("kanade.session-activation.v1\n"+proof_body.dump());binding.pop_back();std::replace(binding.begin(),binding.end(),'+','-');std::replace(binding.begin(),binding.end(),'/','_');
        auto start=io.clock(); auto r=io.request(E::activate_session,{{"ticket",ticket},{"proof",proof},{"channel_binding",binding},{"version",1}},sid);
        wipe(ticket);check_scope(r.at("session"));stage=Stage::activation;observe_lease(r,start);check_activation(r);next_check=0;return;
      }
      need(stage==Stage::ready_frame && msg->at("type")=="ready");stage=Stage::live;next_check=now;next_renew=now+25000;
    }
    if (now<next_check) return;
    next_check=now+(stage==Stage::live?3000:700);
    if (stage==Stage::live && now>=next_renew) {
      auto r=io.request(E::renew_session,json::object(),sid);observe_lease(r,now);
      if (deadline>sent_deadline){io.renew(deadline);sent_deadline=deadline;}next_renew=now+25000;
    } else {
      auto r=io.request(E::read_session,json::object(),sid);need(r.at("role")=="host");check_scope(r.at("session"));
      if(stage==Stage::activation) check_activation(r);
      if(stage==Stage::live || stage==Stage::ready_frame)need(r.at("activation").at("both_activated")==true);
    }
  }
}
