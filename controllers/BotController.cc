#include "BotController.h"
#include "utils/PlanPricing.h"
#include "utils/PaymentConfig.h"
#include "models/User.h"
#include "services/AuthService.h"
#include "services/TeamService.h"
#include "services/CloudProjectService.h"
#include "services/BillService.h"
#include <drogon/drogon.h>
#include <openssl/rand.h>
#include <openssl/hmac.h>
#include <openssl/crypto.h>
#include <regex>
#include <cstring>
#include <cstdlib>
using namespace drogon;
using namespace UEAdminAPI::Services;

namespace {
int period(const orm::Row &r,int months) {
    auto number=[&](const char *key){return r[key].isNull()?0:r[key].as<int>();};
    return UEAdminAPI::utils::PeriodPriceFromConfig(number("price_year"),!r["price_month"].isNull(),
        number("price_month"),!r["price_quarter"].isNull(),number("price_quarter"),months);
}
std::string yuan(int64_t cents) {
    return std::to_string(cents/100)+"."+std::to_string(100+cents%100).substr(1)+" 元";
}
struct Quote {
    std::string sku, label, qrOrigin, error;
    int team=0, channel=0;
    Json::Value invoice;
    bool service=false;
    int64_t cents=0;
    std::string preview() const {
        if(service && cents==0) return label+"。";
        if(service) return label+"，涉及金额 "+yuan(cents)+"。";
        return label+"，应付 "+yuan(cents)+"，渠道 "+(channel==9?"模拟支付":channel==1?"支付宝":"微信")+
            "。确认仅创建待支付订单，不扣款。";
    }
};
Quote quoteFor(int uid,const std::string &op,const std::string &input) {
    Quote q;
    auto db=app().getDbClient();
    std::smatch match;
    if(op=="revoke"){
        q.service=true;
        if(input!="qq" && input!="onebot"){q.error="仅可撤销 qq 或 onebot";return q;}
        auto grants=db->execSqlSync("select count(*) as n from bot_grant where user_id=$1 and channel=$2 and active",uid,input);
        q.label="撤销本人 "+input+" 渠道 "+grants[0]["n"].as<std::string>()+" 个绑定";
        return q;
    }
    if(input.find_first_of("\r\n")!=std::string::npos || input.find('\0')!=std::string::npos){q.error="仅允许单行输入";return q;}
    if(op=="cancel" || op=="invoice" || op=="withdraw"){
        q.service=true;
        q.error="请核实本人订单、申请状态及管理员权限";
        if(op=="cancel"){
            auto rows=db->execSqlSync("select amount_cents from payment_order where user_id=$1 and order_no=$2 "
                "and pay_group is null and status=0 and expire_at>now()",uid,input);
            if(rows.empty()) return q;
            q.cents=rows[0]["amount_cents"].as<int64_t>();
            q.label="取消本人未支付订单 "+input;
        }else{
            auto team=db->execSqlSync("select t.id from team_member m join team t on t.id=m.team_id join role r on r.id=m.role_id "
                "where m.user_id=$1 and m.status=1 and t.status=1 and r.code='team_admin'",uid);
            if(team.size()!=1) return q;
            q.team=team[0]["id"].as<int>();
            if(op=="withdraw"){
                auto rows=db->execSqlSync("select amount_cents from invoice_request where user_id=$1 and team_id=$2 and id::text=$3 and status=1",uid,q.team,input);
                if(rows.empty()) return q;
                q.cents=rows[0]["amount_cents"].as<int64_t>();
                q.label="撤销团队 #"+std::to_string(q.team)+" 的开票申请 #"+input;
            }else{
                if(input.size()>400 || !std::regex_match(input,match,std::regex(R"(([A-Za-z0-9_-]{1,64}) ([^|\r\n]{1,150})\|([A-Za-z0-9]{6,32})\|([^|\s@]+@[^|\s@]+))"))){
                    q.error="私聊格式 /invoice 已付订单号 抬头|税号|邮箱（普通发票）";return q;
                }
                auto rows=db->execSqlSync("select amount_cents from payment_order where user_id=$1 and team_id=$2 and order_no=$3 "
                    "and status=1 and not exists(select 1 from invoice_request where team_id=$2 and $3=any(order_nos) and status in (1,2))",uid,q.team,match[1].str());
                if(rows.empty()) return q;
                q.cents=rows[0]["amount_cents"].as<int64_t>();
                q.invoice["title"]=match[2].str();q.invoice["taxNo"]=match[3].str();q.invoice["email"]=match[4].str();
                q.invoice["amountYuan"]=q.cents/100.0;q.invoice["orderNos"].append(match[1].str());
                q.label="团队 #"+std::to_string(q.team)+" 订单 "+match[1].str()+" 申请普通发票，抬头 "+match[2].str()+"，税号尾号 "+match[3].str().substr(match[3].length()-4)+"，邮箱 "+match[4].str();
            }
        }
        q.error.clear();return q;
    }
    const auto &cfg=app().getCustomConfig();
    const auto &setting=cfg["BotCheckout"];
    q.channel=setting.get("Channel",0).asInt();
    q.qrOrigin=setting.get("QrOrigin","").asString();
    if(q.channel==9){
        if(!cfg["TestMode"].get("Enable",false).asBool() || !std::getenv("UEADMIN_ALLOW_MOCK_PAY"))
            q.error="模拟下单未启用";
    } else if((q.channel!=1 && q.channel!=2) || !PaymentConfig::ChannelReady(q.channel) ||
              (q.channel==1 && PaymentConfig::Alipay().mode!="qr") ||
              !std::regex_match(q.qrOrigin,std::regex("https://[A-Za-z0-9.-]+(:[0-9]+)?")))
        q.error="下单渠道尚未开通";
    if(!q.error.empty()) return q;
    std::smatch m;
    if(op=="recharge"){
        if(!std::regex_match(input,m,std::regex(R"((0|[1-9][0-9]{0,5})(?:\.([0-9]{1,2}))?)"))){
            q.error="请输入人民币元金额，最多两位小数"; return q;
        }
        q.cents=std::stoll(m[1].str())*100+std::stoi((m[2].str()+"00").substr(0,2));
        if(q.cents<1 || q.cents>10000000) q.error="单笔充值限 0.01 至 100000 元";
        q.label="充值至本人余额，账号 #"+std::to_string(uid);
        return q;
    }
    if(op=="addon"){
        if(!BillService::AddonQuote(input,q.cents,q.label)){q.error="未知加购商品";return q;}
        q.sku=input;
    }else{
    if(!std::regex_match(input,m,std::regex("([a-z0-9]{1,24}) (1|3|12)"))){
        q.error="请指定套餐代码和月数，例如 /buy plus 3"; return q;
    }
    auto plan=db->execSqlSync("select name,price_year,price_month,price_quarter from plan_config "
        "where status=1 and not quote_only and code=$1",m[1].str());
    if(plan.empty() || (q.cents=int64_t(period(plan[0],std::stoi(m[2].str())))*100)<=0){
        q.error="该套餐或周期不支持在线购买，请用 /plans 查看"; return q;
    }
    q.sku="sub_"+m[1].str()+"_"+m[2].str()+"m";
    q.label=
        plan[0]["name"].as<std::string>()+" ("+m[1].str()+") "+m[2].str()+" 个月，已有有效订阅时顺延";
    }
    auto teams=db->execSqlSync("select t.id,t.name from team_member tm join team t on t.id=tm.team_id "
        "join role r on r.id=tm.role_id where tm.user_id=$1 and tm.status=1 and t.status=1 and r.code='team_admin'",uid);
    if(teams.size()!=1){q.error="仅团队管理员可以购买套餐";return q;}
    q.team=teams[0]["id"].as<int>();
    q.label="团队 #"+std::to_string(q.team)+" "+teams[0]["name"].as<std::string>()+" 购买 "+q.label;
    if(q.label.find_first_of("\r\n")!=std::string::npos) q.error="团队或套餐名称无效";
    return q;
}
std::string secret() {
    const char *s = std::getenv("UE_BOT_SECRET");
    return s && strlen(s) >= 64 ? s : "";
}
std::string randomHex(size_t n) {
    std::string bytes(n, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(bytes.data()), n) != 1)
        throw std::runtime_error("RNG");
    return utils::binaryStringToHex((const unsigned char*)bytes.data(), n);
}
std::string digest(const std::string &s) { return utils::getSha256(s); }
HttpResponsePtr page(const std::string &body) {
    HttpViewData data;
    data.insertAsString("content",body);
    auto r = HttpResponse::newHttpViewResponse("bot_grant.csp",data);
    r->setContentTypeCode(CT_TEXT_HTML);
    r->addHeader("Cache-Control","no-store");
    r->addHeader("Referrer-Policy","same-origin");
    r->addHeader("Content-Security-Policy","default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'");
    return r;
}
HttpResponsePtr reply(std::string text, bool ok=false) {
    Json::Value j;
    j["ok"]=ok;
    j["text"]=text;
    auto r=HttpResponse::newHttpJsonResponse(j);
    r->addHeader("Cache-Control","no-store");
    return r;
}
const char *form=R"html(
<form method=post action="/bot/device">
<label><input required type=checkbox name=agree value=yes> 基础查询 · 套餐、用量、云空间和团队角色</label>
<label><input type=checkbox name=billing value=yes> 账单查询 · 余额、最近五笔订单和交易</label>
<label><input type=checkbox name=edits value=yes> 允许修改昵称和提交反馈，每次写入仍需私聊确认</label>
<p class="warn">仅授权本人刚发起的请求。确认后立即生效，有效期 24 小时，随时可以撤销。若验证码来自他人，请关闭页面。</p>
<button name=consent value=yes>确认授权</button></form>)html";
const char *controls=R"html(
<h3>当前浏览器</h3><form method=post><button name=manage value=status>授权详情与最近调用</button></form>
<form method=post><button name=manage value=view>查看最近的 IRC 查询结果</button>
<button name=manage value=revoke>撤销本浏览器绑定</button></form>)html";
}

Task<HttpResponsePtr> BotController::device(HttpRequestPtr req) {
    const auto origin=std::getenv("UE_BOT_ORIGIN");
    if(secret().empty() || !origin || std::string(origin).find("https://")!=0)
        co_return HttpResponse::newNotFoundResponse();
    if(req->method()==Get) co_return page(controls);
    if(req->getHeader("origin")!=origin || !req->query().empty() || req->body().size()>2048 ||
       req->getHeader("content-type").find("application/x-www-form-urlencoded")!=0)
        co_return page("无效请求");
    auto db=app().getDbClient();
    auto field=[&](const char *k){return req->getParameter(k);};
    try {
        if(!field("manage").empty()) {
            auto hash=digest(req->getCookie("__Host-uebot"));
            if(field("manage")=="revoke") {
                db->execSqlSync("delete from bot_grant where browser_hash=$1",hash);
                co_return page("已撤销当前授权");
            }
            if(field("manage")=="status"){
                auto grants=db->execSqlSync("select g.subject,g.channel,g.billing,g.edits,g.active,"
                    "to_char(g.expires at time zone 'Asia/Shanghai','YYYY-MM-DD HH24:MI') as deadline "
                    "from bot_grant g join \"user\" u on g.user_id=u.id where browser_hash=$1 and expires>now() "
                    "and u.status=1 and not u.must_change_pwd and (u.pwd_updated_at is null or u.pwd_updated_at<=approved_at)",hash);
                if(grants.empty()) co_return page("当前浏览器没有有效授权。");
                auto g=grants[0];
                std::string body="<p>渠道 "+g["channel"].as<std::string>()+(g["active"].as<bool>()?" 已生效":" 待确认")+
                    "，北京时间 "+g["deadline"].as<std::string>()+" 到期</p><p>基础查询"+
                    (g["billing"].as<bool>()?"、账单":"")+(g["edits"].as<bool>()?"、确认写入":"")+"</p><ol>";
                auto events=db->execSqlSync("select operation,outcome,to_char(at_time at time zone 'Asia/Shanghai','MM-DD HH24:MI') as stamp "
                    "from bot_audit a join bot_grant g on a.subject=g.subject where g.browser_hash=$1 and a.at_time>=g.approved_at "
                    "order by a.at_time desc limit 10",hash);
                for(auto e:events) body+="<li>"+e["stamp"].as<std::string>()+" "+e["operation"].as<std::string>()+
                    (e["outcome"].as<std::string>()=="ok"?" 完成":" 收到请求")+"</li>";
                co_return page(body+"</ol>"+controls);
            }
            auto rows=db->execSqlSync("select result from bot_grant g join \"user\" u on u.id=g.user_id "
                "where browser_hash=$1 and active and expires>now() and result_until>now() and u.status=1 "
                "and not u.must_change_pwd and (u.pwd_updated_at is null or u.pwd_updated_at<=approved_at)",hash);
            if(rows.empty()) co_return page(std::string("暂无有效结果。")+controls);
            co_return page("<pre>"+HttpViewData::htmlTranslate(rows[0]["result"].as<std::string>())+"</pre>"+controls);
        }
        const auto bad=page("账号、设备码或授权信息无效，请重新核对。");
        if(field("consent")=="yes"){
            auto pending=req->getCookie("__Host-uepending");
            if(field("agree")!="yes" || pending.size()!=64 || field("nonce").size()!=64) co_return bad;
            auto cookie=randomHex(32);
            auto changed=db->execSqlSync("update bot_grant g set pin_hash=null,active=true,browser_hash=$1,"
                "billing=$2,edits=$3,expires=now()+interval '24 hours' from \"user\" u where g.user_id=u.id "
                "and g.pin_hash=$4 and not g.active and g.device_hash is null and g.expires>now() "
                "and u.status=1 and not u.must_change_pwd and (u.pwd_updated_at is null or u.pwd_updated_at<=g.approved_at) returning g.version",
                digest(cookie),field("billing")=="yes",field("edits")=="yes",digest(pending+field("nonce")));
            if(changed.empty()) co_return bad;
            auto r=page(std::string("<p class='sub'>授权已生效。请回原私聊直接提问，无需再发送验证码。</p>")+controls);
            r->addHeader("Set-Cookie","__Host-uebot="+cookie+"; Secure; HttpOnly; SameSite=Strict; Path=/; Max-Age=86400");
            co_return r;
        }
        auto userCode=field("user_code");
        if(userCode.size()!=8 || userCode.front()!='0' || field("passWord").empty()) co_return bad;
        auto code=digest(userCode);
        auto pending=db->execSqlSync("update bot_grant set attempts=attempts+1 where device_hash=$1 and "
            "not active and attempts<5 and expires>now() returning channel,version",code);
        if(pending.empty()) co_return bad;
        auto users=db->execSqlSync("select * from \"user\" where name=$1 and status=1 and not must_change_pwd",field("userName"));
        if(users.size()!=1) co_return bad;
        drogon_model::UEAdminAPI::User user(users[0]);
        if(!user.getPasswordHash() || !user.getPasswordSalt() || user.getPasswordHash()->size()!=64 ||
           user.getPasswordSalt()->empty() || !AuthService::Instance()->VerifyPasswordHash(
               field("passWord"),user.getPasswordHash(),user.getPasswordSalt())) co_return bad;
        auto nonce=randomHex(32), cookie=randomHex(32);
        auto rows=db->execSqlSync("update bot_grant set device_hash=null,pin_hash=$1,user_id=$2,"
            "approved_at=now(),expires=now()+interval '5 minutes' where device_hash=$3 and version=$4 and expires>now() returning channel",
            digest(cookie+nonce),user.getValueOfId(),code,pending[0]["version"].as<std::string>());
        if(rows.empty()) co_return bad;
        std::string body="<p class='sub'>账号 "+HttpViewData::htmlTranslate(field("userName"))+
            " · 渠道 "+rows[0]["channel"].as<std::string>()+"<br>核对私聊验证码 <b>"+HttpViewData::htmlTranslate(userCode)+"</b>，请在 5 分钟内确认</p>"+form;
        body.insert(body.find("<label>"),"<input type=hidden name=nonce value='"+nonce+"'>");
        auto r=page(body);
        r->addHeader("Set-Cookie","__Host-uepending="+cookie+"; Secure; HttpOnly; SameSite=Strict; Path=/; Max-Age=300");
        co_return r;
    } catch(...) { co_return page("授权暂不可用"); }
}

Task<HttpResponsePtr> BotController::dispatch(HttpRequestPtr req) {
    const auto key=secret();
    const auto &provided=req->getHeader("x-bot-key");
    if(key.empty() || key.size()!=provided.size() || CRYPTO_memcmp(key.data(),provided.data(),key.size())!=0)
        co_return HttpResponse::newNotFoundResponse();
    if(req->body().size()>4096) co_return reply("请求过长");
    auto j=req->getJsonObject();
    if(!j || !j->isObject()) co_return reply("请求无效");
    for(auto &k:j->getMemberNames())
        if((k!="subject" && k!="version" && k!="op" && k!="value" && k!="channel") || !(*j)[k].isString())
            co_return reply("请求无效");
    auto sub=(*j)["subject"].asString(), ver=(*j)["version"].asString();
    auto op=(*j)["op"].asString(), value=(*j)["value"].asString(), channel=(*j)["channel"].asString();
    static const std::regex id("[a-f0-9]{64}");
    if(!std::regex_match(sub,id) || !std::regex_match(ver,id) ||
       !std::regex_match(op,std::regex("[a-z]{1,20}")) ||
       (channel!="irc" && channel!="qq" && channel!="onebot")) co_return reply("参数无效");
    // Only the dedicated IRC bridge may assert a UE identity. Never accept a nick or a model argument.
    const auto session=req->getHeader("x-ue-irc-session");
    const auto account=req->getHeader("x-ue-irc-account");
    const bool direct=!account.empty();
    if(direct){
        const auto k=std::getenv("UE_BOT_IRC_KEY");
        if(channel!="irc" || !k || strlen(k)<64 || !std::regex_match(account,std::regex("[A-Za-z0-9_.-]{1,29}")))
            co_return reply("未启用 IRC 身份验证");
        unsigned char mac[EVP_MAX_MD_SIZE];
        unsigned int n=0;
        if(!HMAC(EVP_sha256(),k,strlen(k),reinterpret_cast<const unsigned char*>(account.data()),account.size(),mac,&n) ||
           n!=32) co_return reply("IRC 身份不匹配");
        auto expected=utils::binaryStringToHex(mac,n);
        for(auto &ch:expected) ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if(CRYPTO_memcmp(expected.data(),sub.data(),64)) co_return reply("IRC 身份不匹配");
        if(op=="bind" || op=="poll") co_return reply("请使用 IRC 登录身份");
    }
    auto db=app().getDbClient();
    try {
        if(op=="poll"){
            auto state=db->execSqlSync("select active from bot_grant where subject=$1 and version=$2 and channel=$3 and expires>now()",sub,ver,channel);
            if(state.empty()) co_return reply("expired");
            if(!state[0]["active"].as<bool>()) co_return reply("pending");
            co_return reply("active",true);
        }
        auto recent=db->execSqlSync("select count(*) as n from bot_audit where subject=$1 and at_time>now()-interval '1 minute'",sub);
        if(recent[0]["n"].as<int>()>=30 && op!="unbind") co_return reply("请稍后再试");
        auto audit=db->execSqlSync("insert into bot_audit(subject,operation,outcome) values($1,$2,'requested') returning at_time::text as stamp",sub,op);
        auto done=[&]{
            db->execSqlSync("update bot_audit set outcome='ok' where subject=$1 and operation=$2 and at_time=$3::timestamptz",
                sub,op,audit[0]["stamp"].as<std::string>());
        };
        if(op=="bind"){
            unsigned char bytes[7];
            if(RAND_bytes(bytes,7)!=1) co_return reply("授权暂不可用");
            std::string code="0";
            for(auto b:bytes) code+="ABCDEFGHJKLMNPQRSTUVWXYZ23456789"[b&31];
            db->execSqlSync("delete from bot_grant where expires<=now()");
            db->execSqlSync("delete from bot_audit where at_time<now()-interval '30 days'");
            auto rows=db->execSqlSync("insert into bot_grant(subject,version,channel,device_hash,expires) "
                "values($1,$2,$3,$4,now()+interval '10 minutes') on conflict(subject) do update set "
                "version=excluded.version,device_hash=excluded.device_hash,expires=excluded.expires,"
                "attempts=0,pin_hash=null,browser_hash=null,user_id=null,approved_at=null "
                "where not bot_grant.active returning version",sub,ver,channel,digest(code));
            if(rows.empty()) co_return reply("已有绑定，请从原授权浏览器撤销或等待过期");
            done();
            co_return reply("设备码 "+code+"（10 分钟有效）。请在网页输入验证码，登录后核对 "+channel+" 权限并确认。授权后直接提问，不要转发验证码。",true);
        }
        if(op=="unbind"){
            db->execSqlSync("delete from bot_grant where subject=$1 and version=$2",sub,ver);
            if(!db->execSqlSync("select 1 from bot_grant where subject=$1 and active and expires>now()",sub).empty())
                co_return reply("请在原授权浏览器撤销绑定");
            done();
            co_return reply("绑定已解除",true);
        }
        if(direct){
            if(op!="alerts" || !session.empty()) db->execSqlSync("delete from bot_grant where subject=$1 and expires<=now()",sub);
            // Keep the grant tied to the exact database principal, even if a name is reused.
            auto principal=db->execSqlSync("select id from \"user\" where name=$1 and status=1 and not must_change_pwd",account);
            if(principal.size()!=1) co_return reply("当前 IRC 账号不可用");
            int userId=principal[0]["id"].as<int>();
            if(op!="alerts" || !session.empty()) db->execSqlSync("insert into bot_grant(subject,version,channel,user_id,active,billing,edits,approved_at,expires) "
                "values($1,$2,'irc',$3,true,true,false,now(),now()+interval '24 hours') on conflict(subject) do nothing",sub,ver,userId);
            auto live=db->execSqlSync("select 1 from bot_grant where subject=$1 and version=$2 and channel='irc' and user_id=$3 "
                "and browser_hash is null and active and expires>now()",sub,ver,userId);
            if(live.empty()) co_return reply("登录状态已变化，请发送 /unbind 后再发送 /bind");
            if(op=="enableedits"){
                auto enabled=db->execSqlSync("update bot_grant g set edits=true from \"user\" u where g.subject=$1 and g.version=$2 "
                    "and g.user_id=u.id and (u.pwd_updated_at is null or u.pwd_updated_at<=g.approved_at) returning g.subject",sub,ver);
                if(enabled.empty()) co_return reply("授权已失效，请重新登录");
                done();
                co_return reply("已开启写入，每次仍须核对预览并确认。",true);
            }
        }
        auto rows=db->execSqlSync("select g.user_id,g.billing,g.edits from bot_grant g join \"user\" u on u.id=g.user_id "
            "where subject=$1 and version=$2 and channel=$3 and active and expires>now() and u.status=1 "
            "and not u.must_change_pwd and (u.pwd_updated_at is null or u.pwd_updated_at<=approved_at)",sub,ver,channel);
        if(rows.empty()) co_return reply("请先 /bind 验证账号");
        int uid=rows[0]["user_id"].as<int>();
        std::string text;
        if(op=="whoami") text="已绑定 UE 账号，编号尾数 "+std::to_string(uid%100);
        else if(op=="usage"){
            auto sums=db->execSqlSync("select count(*) as n,coalesce(sum(total_tokens),0) as total from ai_usage_log "
                "where user_id=$1 and created_at >= date_trunc('month',now() at time zone 'Asia/Shanghai') at time zone 'Asia/Shanghai' "
                "and created_at<=now()",uid);
            text="本月个人 AI 请求 "+sums[0]["n"].as<std::string>()+" 次，共 "+sums[0]["total"].as<std::string>()+" tokens";
        } else if(op=="plan" || op=="quota" || op=="plans"){
            auto info=TeamService::GetBootstrap(uid);
            if(info.code!=0 || info.jsondata["userId"].asInt()!=uid) co_return reply("暂时无法读取账号");
            const auto &data=info.jsondata;
            if(op!="quota"){
                const auto &s=data["subscription"];
                text=s["active"].asBool() ? "当前套餐 "+s["plan"].asString() : "暂无有效套餐";
                if(!s["endDate"].asString().empty()) text+="，到期日 "+s["endDate"].asString()+
                    "，剩余 "+std::to_string(std::max(0,s["remainingDays"].asInt()))+" 天";
                if(op=="plans"){
                    auto plans=db->execSqlSync("select code,name,price_year,price_month,price_quarter,quote_only,"
                        "seats,cloud_gb,credits from plan_config where status=1 order by sort_order,code limit 11");
                    text+="\n套餐目录（元，最多十项）";
                    if(plans.empty()) text+=" 暂无记录";
                    int n=0;
                    for(const auto &r:plans){
                        if(++n>10){text+="\n仅显示前十项";break;}
                        text+="\n"+r["name"].as<std::string>()+" ("+r["code"].as<std::string>()+") ";
                        if(r["quote_only"].as<bool>()) text+="需询价";
                        else {
                            bool any=false;
                            for(int m:{1,3,12}) if(int price=period(r,m);price>0){
                                text+=std::to_string(m)+"个月 "+std::to_string(price)+"元 ";
                                any=true;
                            }
                            if(!any) text+="无付费周期";
                            int64_t monthly=period(r,1), yearly=period(r,12);
                            if(monthly>0 && yearly>0){
                                int64_t delta=12*monthly-yearly;
                                text+="连续月付12个月 "+std::to_string(12*monthly)+"元，年付"+
                                      (delta>=0?"节省":"多付")+std::to_string(std::abs(delta))+"元 ";
                            }
                        }
                        text+=" 席位 "+r["seats"].as<std::string>()+" 云空间 "+r["cloud_gb"].as<std::string>()+
                            "GB 积分 "+r["credits"].as<std::string>();
                    }
                }
            } else if(!data["featureAuth"]["cloud_project"].asBool()) text="云空间未开通";
            else {
                auto status=CloudProjectService::Status(uid);
                if(status.code!=0 || !status.jsondata["enabled"].asBool()) text="云空间暂不可用";
                else text="团队云空间已用 "+std::to_string(status.jsondata["usedBytes"].asInt64()/1048576)+
                    " MiB，总容量 "+std::to_string(status.jsondata["quotaBytes"].asInt64()/1048576)+" MiB";
            }
        }
        else if(op=="team"){
            auto info=TeamService::GetBootstrap(uid);
            if(info.code!=0 || info.jsondata["userId"].asInt()!=uid) co_return reply("无法读取团队");
            const auto &team=info.jsondata["team"];
            text=team["status"].asInt()==1 ? "本人团队角色 "+team["roleCode"].asString() : "暂无有效团队";
        } else if(direct && op=="alerts" && rows[0]["billing"].as<bool>()){
            auto info=TeamService::GetBootstrap(uid);
            if(info.code!=0 || info.jsondata["userId"].asInt()!=uid) co_return reply("授权无效");
            auto &data=info.jsondata;
            Json::Value out;
            out["balance"]=data["balanceCents"];
            if(data["subscription"]["active"].asBool()) out["days"]=data["subscription"]["remainingDays"];
            if(data["featureAuth"]["cloud_project"].asBool()){
                auto cloud=CloudProjectService::Status(uid);
                if(cloud.code==0 && cloud.jsondata["quotaBytes"].asInt64()>0)
                    out["cloud"]=int(100.0*cloud.jsondata["usedBytes"].asDouble()/cloud.jsondata["quotaBytes"].asDouble());
            }
            auto signals=db->execSqlSync("select (select count(*) from payment_order where user_id=$1 and status=1) as paid,"
                "(select count(*) from invoice_request where user_id=$1 and status=2) as issued,"
                "(select coalesce(max(id),0) from installer_version where status=1) as releaseid",uid);
            for(auto k:{"paid","issued","releaseid"}) out[k]=signals[0][k].as<int>();
            auto signals2=db->execSqlSync("select case when credits_valid_until>now() then remaining_credits end as credits,"
                "invitation_seq from bot_user_signal where user_id=$1",uid);
            out["invite"]=0;
            if(!signals2.empty()){
                out["invite"]=static_cast<Json::Int64>(signals2[0]["invitation_seq"].as<int64_t>());
                if(!signals2[0]["credits"].isNull()) out["credits"]=static_cast<Json::Int64>(signals2[0]["credits"].as<int64_t>());
            }
            text=out.toStyledString();
        } else if(direct && op=="grants"){
            text="本人有效授权（北京时间）";
            for(auto &g:db->execSqlSync("select channel,billing,edits,to_char(expires at time zone 'Asia/Shanghai','YYYY-MM-DD HH24:MI') as deadline "
                "from bot_grant where user_id=$1 and active and expires>now() order by expires desc limit 15",uid))
                text+="\n"+g["channel"].as<std::string>()+" "+g["deadline"].as<std::string>()+(g["billing"].as<bool>()?" 账单":"")+(g["edits"].as<bool>()?" 写入":"");
            text+="\n/revoke qq 或 /revoke onebot 可预览撤销该渠道全部当前授权";
        } else if((direct || channel!="irc") && op=="trends" && rows[0]["billing"].as<bool>()){
            auto rows30=db->execSqlSync("select count(*) as n,coalesce(sum(abs(amount_cents)),0) as cost,"
                "coalesce(max(abs(amount_cents)),0) as peak from balance_txn where user_id=$1 and type=2 "
                "and created_at between now()-interval '30 days' and now()",uid);
            auto cost=rows30[0]["cost"].as<int64_t>();
            auto peak=rows30[0]["peak"].as<int64_t>();
            auto n=rows30[0]["n"].as<int>();
            text="近30天本人余额消费 "+std::to_string(n)+" 笔，合计 "+yuan(cost)+"，单笔最高 "+yuan(peak);
            if(cost>0){
                auto account=TeamService::GetBootstrap(uid);
                if(account.code==0){
                    auto balance=account.jsondata["balanceCents"].asInt64();
                    text+="，按30天日均消费且无新增充值估计余额可用 "+std::to_string(balance*30/cost)+" 天";
                }
                if(n>=4 && peak>3.0*cost/n) text+="。最高单笔超过平均值三倍，请核对交易，不能据此判定异常";
            }else text+="，无消费样本，不能预测耗尽时间";
            auto usage=db->execSqlSync("select model,count(*) as n,sum(total_tokens) as tokens from ai_usage_log "
                "where user_id=$1 and created_at between now()-interval '30 days' and now() group by model order by tokens desc limit 5",uid);
            for(auto &r:usage) text+="\n"+r["model"].as<std::string>().substr(0,80)+" "+r["n"].as<std::string>()+" 次 "+r["tokens"].as<std::string>()+" tokens";
        } else if((direct || channel!="irc") && op=="history"){
            std::smatch m;
            if(!std::regex_match(value,m,std::regex(R"((day|month) (\d{4}-\d\d-\d\d) (\d{4}-\d\d-\d\d))")))
                co_return reply("格式 /history day 或 month 起始日期 结束日期，日期 YYYY-MM-DD");
            auto stats=db->execSqlSync("select to_char(created_at at time zone 'Asia/Shanghai',case when $2='day' then 'YYYY-MM-DD' else 'YYYY-MM' end) as bucket,"
                "count(*) as n,coalesce(sum(total_tokens),0) as tokens from ai_usage_log where user_id=$1 "
                "and created_at >= $3::date::timestamp at time zone 'Asia/Shanghai' and created_at < ($4::date+1)::timestamp at time zone 'Asia/Shanghai' "
                "and created_at<=now() and $4::date-$3::date between 0 and 365 group by 1 order by 1 desc limit 32",uid,m[1].str(),m[2].str(),m[3].str());
            text="本人 AI 用量（北京时间，含首尾，最多366天）";
            if(stats.empty()) text+=" 无数据或范围无效";
            int n=0;
            for(auto &r:stats){
                if(++n>31){text+="\n仅列最近31项，请缩小范围";break;}
                text+="\n"+r["bucket"].as<std::string>()+" "+r["n"].as<std::string>()+" 次 "+r["tokens"].as<std::string>()+" tokens";
            }
        } else if((direct || channel!="irc") && op=="versions"){
            auto versions=db->execSqlSync("select product,version,left(coalesce(notes,''),120) as notes from installer_version where status=1 order by id desc limit 5");
            text=versions.empty()?"暂无已发布版本":"最近发布";
            for(auto &r:versions) text+="\n"+r["product"].as<std::string>()+" "+r["version"].as<std::string>()+" "+r["notes"].as<std::string>();
        } else if((direct || channel!="irc") && op=="addons"){
            text="团队管理员可加购";
            for(auto sku:{"credits_500","storage_100gb","storage_500gb"}){
                int64_t price=0;std::string name;
                if(BillService::AddonQuote(sku,price,name)) text+="\n"+name+" "+yuan(price)+" "+sku;
            }
            auto info=TeamService::GetBootstrap(uid);
            if(info.code!=0) co_return reply("权益查询失败");
            text+="\n当前有效加购 "+std::to_string(info.jsondata["addons"]["credits"].asInt())+" 积分，"+
                std::to_string(info.jsondata["addons"]["storageGb"].asInt())+" GB。加购总量不代表剩余量。";
        } else if((direct || channel!="irc") && op=="invoices" && rows[0]["billing"].as<bool>()){
            auto data=TeamService::ListInvoices(uid,0,1,10);
            if(data.code!=0) co_return reply("开票记录仅限团队管理员");
            text="团队最近十张开票申请";
            if(data.jsondata["items"].empty()) text+=" 暂无记录";
            for(const auto &item:data.jsondata["items"]){
                int st=item["status"].asInt();
                text+="\n#"+item["id"].asString()+" "+yuan(item["amountCents"].asInt64())+
                    (st==1?" 待开票":st==2?" 已开票":st==3?" 已驳回":" 已取消");
            }
        } else if(direct && op=="pay" && rows[0]["billing"].as<bool>()){
            if(!std::regex_match(value,std::regex("BO[0-9]{20}"))) co_return reply("请提供完整订单号");
            auto data=co_await BillService::GetOrder(uid,value);
            if(data.code!=0 || data.jsondata["orderNo"].asString()!=value) co_return reply("订单不可用");
            const auto &o=data.jsondata;
            if(o["status"].asInt()!=0 || db->execSqlSync("select 1 from payment_order where user_id=$1 and order_no=$2 and status=0 and expire_at>now()",uid,value).empty()) co_return reply("订单已结束，请查订单详情");
            auto origin=app().getCustomConfig()["BotCheckout"].get("QrOrigin","").asString();
            text="待支付 "+value+" "+yuan(o["amountCents"].asInt64());
            if(o["channel"].asInt()==9) text+=" 模拟支付，不提供真实付款入口";
            else if(!o["qrContent"].asString().empty() && std::regex_match(origin,std::regex("https://[A-Za-z0-9.-]+(:[0-9]+)?")))
                text+=" 官方二维码 "+origin+"/api/bill/qr/"+value;
            else co_return reply("二维码暂不可用");
        } else if((direct || channel!="irc") && (op=="recent" || op=="order" || op=="searchorders") && rows[0]["billing"].as<bool>()){
            if(op=="order" && !std::regex_match(value,std::regex("[A-Za-z0-9_-]{1,64}")))
                co_return reply("请提供完整订单号");
            std::smatch f;
            if(op=="searchorders" && !std::regex_match(value,f,std::regex(R"((all|paid|pending|expired|closed) ([1-9]\d{0,3})(?: (\d{4}-\d\d-\d\d) (\d{4}-\d\d-\d\d))?)")))
                co_return reply("格式 /searchorders all|paid|pending|expired|closed 页码 [起始日期 结束日期]");
            bool filter=op=="searchorders";
            auto list=db->execSqlSync("select order_no,amount_cents,status,channel,product_code,team_id,"
                "(select name from plan_config where code=split_part(product_code,'_',2)) as plan_name,"
                "to_char(created_at at time zone 'Asia/Shanghai','YYYY-MM-DD HH24:MI') as created,"
                "to_char(expire_at at time zone 'Asia/Shanghai','YYYY-MM-DD HH24:MI') as deadline,"
                "coalesce(expire_at<=now(),false) as expired from payment_order where user_id=$1 "
                "and ($2::text='' or order_no=$2) and ($3='all' or $3=case when status=1 then 'paid' when status=2 then 'closed' "
                "when expire_at<=now() then 'expired' else 'pending' end) and created_at >= $4::date::timestamp at time zone 'Asia/Shanghai' "
                "and created_at < ($5::date+1)::timestamp at time zone 'Asia/Shanghai' order by created_at desc,id desc limit 5 offset $6::int",
                uid,op=="order"?value:std::string(),filter?f[1].str():"all",filter&&f[3].matched?f[3].str():"1970-01-01",
                filter&&f[4].matched?f[4].str():"9999-12-30",filter?(std::stoi(f[2].str())-1)*5:0);
            text=op=="order"?"订单详情":"最近订单（最多五笔）";
            if(filter) text="订单筛选 第 "+f[2].str()+" 页（每页五笔）";
            if(list.empty()) text+=" 暂无记录";
            for(const auto &r:list){
                int status=r["status"].as<int>(), ch=r["channel"].as<int>();
                bool expired=r["expired"].as<bool>();
                auto sku=r["product_code"].isNull()?"":r["product_code"].as<std::string>();
                int64_t unused=0;std::string name;
                if(BillService::AddonQuote(sku,unused,name)) sku=name;
                std::smatch subPlan;
                if(std::regex_match(sku,subPlan,std::regex("sub_([a-z0-9]+)_(1|3|12)m"))){
                    auto name=r["plan_name"].isNull()?subPlan[1].str():r["plan_name"].as<std::string>();
                    sku=name+" "+subPlan[2].str()+" 个月";
                }
                text+="\n"+r["order_no"].as<std::string>()+" "+(sku.empty()?"余额充值":sku)+" "+
                    yuan(r["amount_cents"].as<int64_t>())+" 渠道 "+(ch==9?"模拟支付":ch==1?"支付宝":ch==2?"微信":"其他")+"，状态 "+
                    (status==1?"已支付":status==2?"已关闭":status!=0?"状态未知":expired?"已过期":"待支付")+
                    " 创建于 "+r["created"].as<std::string>();
                if(!r["team_id"].isNull()) text+=" 团队 #"+r["team_id"].as<std::string>();
                if(status==0 && !expired && !r["deadline"].isNull()) text+=" 截止 "+r["deadline"].as<std::string>();
            }
        } else if((op=="orders" || op=="transactions" || op=="balance") && rows[0]["billing"].as<bool>()){
            auto money=[](Json::Int64 amount){
                return std::to_string(amount/100)+"."+std::to_string(100+amount%100).substr(1)+" 元";
            };
            if(op=="balance"){
                auto info=TeamService::GetBootstrap(uid);
                if(info.code!=0 || info.jsondata["userId"].asInt()!=uid) co_return reply("无法读取余额");
                text="个人余额 "+money(info.jsondata["balanceCents"].asInt64());
            }else{
                bool orders=op=="orders";
                auto info=orders ? BillService::ListOrders(uid,1,5) : BillService::ListTransactions(uid,0,1,5);
                if(info.code!=0) co_return reply("暂时无法读取账单");
                text=orders ? "最近已付订单（最多五笔）" : "最近交易（最多五笔）";
                if(info.jsondata["items"].empty()) text+=" 暂无记录";
                for(auto &item:info.jsondata["items"]){
                    std::string label;
                    if(!orders){
                        int type=item["type"].asInt();
                        label=type==1?"充值 ":type==2?"消费 ":type==3?"退款 ":"其他 ";
                    }
                    text+="\n"+item[orders?"paidAt":"createdAt"].asString().substr(0,10)+" "+
                        label+money(item["amountCents"].asInt64());
                }
            }
        }
        else if(direct && op=="discard"){
            db->execSqlSync("update bot_grant set draft=null,draft_op=null,confirm_hash=null,confirm_until=null "
                "where subject=$1 and version=$2",sub,ver);
            text="已清除待确认预览，不影响已创建的订单。";
        }
        else if(direct && (op=="buy" || op=="recharge" || op=="addon" || op=="revoke" || op=="cancel" || op=="invoice" || op=="withdraw") && rows[0]["edits"].as<bool>() && rows[0]["billing"].as<bool>()){
            if(!std::regex_match(session,id)) co_return reply("无法验证私聊会话");
            auto q=quoteFor(uid,op,value);
            if(!q.error.empty()) co_return reply(q.error);
            auto pin=randomHex(6);
            db->execSqlSync("update bot_grant set draft=$1,draft_op=$2,confirm_hash=$3,"
                "confirm_until=now()+interval '5 minutes' where subject=$4 and version=$5 and active and edits and billing",
                value+"\n"+q.preview(),op,digest(session+pin),sub,ver);
            text=q.preview()+"请在 5 分钟内在本私聊发送下行命令。过期请重新预览，放弃请发 /discard。\n/confirm "+pin;
        }
        else if((op=="feedback" || op=="nickname") && rows[0]["edits"].as<bool>()){
            if(value.empty() || value.size()>(op=="nickname"?64:240) ||
                value.find_first_of("\r\n")!=std::string::npos || value.find('\0')!=std::string::npos ||
                value.find("[CQ:")!=std::string::npos)
                co_return reply("仅允许单行纯文本，昵称最多 64 字节，反馈最多 240 字节");
            auto pin=randomHex(6);
            db->execSqlSync("update bot_grant set draft=$1,draft_op=$2,confirm_hash=$3,"
                "confirm_until=now()+interval '2 minutes' where subject=$4 and version=$5 and active and edits",
                value,op,digest(pin),sub,ver);
            text=(op=="nickname"?"修改昵称为「":"提交反馈「")+value+"」。如确认，请在两分钟内发送\n/confirm "+pin;
        } else if(op=="confirm" && rows[0]["edits"].as<bool>()){
            // Consume once under row lock. Local edits commit here. Billing revalidates the quote before dispatch.
            auto changed=db->execSqlSync(
                "with pending as (select g.subject,g.version,g.draft,g.draft_op,g.user_id,u.name from bot_grant g "
                "join \"user\" u on g.user_id=u.id where g.subject=$1 and g.version=$2 and active and edits "
                "and ((draft_op in ('nickname','feedback') and confirm_hash=$3) or "
                "(draft_op in ('buy','recharge','addon','revoke','cancel','invoice','withdraw') and billing and $4::boolean and confirm_hash=$5)) "
                "and expires>now() and confirm_until>now() and u.status=1 and not u.must_change_pwd "
                "and (u.pwd_updated_at is null or u.pwd_updated_at<=approved_at) for update of g), "
                "consumed as (update bot_grant g set confirm_hash=null,draft=null,draft_op=null,confirm_until=null,"
                "result=null from pending p where g.subject=p.subject and g.version=p.version "
                "returning p.draft,p.draft_op,p.user_id,p.name), "
                "nick as (update \"user\" u set nick_name=c.draft from consumed c where u.id=c.user_id "
                "and c.draft_op='nickname' returning u.id), "
                "feedback as (insert into user_feedback(user_id,user_name,category,content) select user_id,name,2,draft "
                "from consumed where draft_op='feedback' returning id) select draft_op,draft,user_id from consumed",
                sub,ver,digest(value),direct && std::regex_match(session,id)?"true":"false",digest(session+value));
            if(changed.size()!=1) co_return reply("确认已失效或操作已处理。请先核实结果，若已过期请重新预览。");
            auto kind=changed[0]["draft_op"].as<std::string>();
            if(kind!="nickname" && kind!="feedback"){
                auto draft=changed[0]["draft"].as<std::string>();
                auto input=draft.substr(0,draft.find('\n'));
                auto q=quoteFor(uid,kind,input);
                if(!q.error.empty() || changed[0]["user_id"].as<int>()!=uid || draft!=input+"\n"+q.preview())
                    co_return reply("价格、权限或渠道已变化，请重新预览");
                if(kind=="revoke"){
                    db->execSqlSync("delete from bot_grant where user_id=$1 and channel=$2 and active",uid,input);
                    text="已撤销 "+input+" 绑定";
                }else if(kind=="cancel"){
                    if(!co_await BillService::ClosePersonalOrder(uid,input)) co_return reply("未能确认关单，请查订单状态");
                    text="已取消订单 "+input;
                }else if(kind=="withdraw" || kind=="invoice"){
                    auto result=kind=="invoice"?TeamService::ApplyInvoice(uid,q.invoice):TeamService::CancelInvoice(uid,std::stoll(input));
                    if(result.code!=0) co_return reply("开票操作失败，请检查重复申请、权限和状态");
                    text=kind=="invoice"?"已提交开票申请 #"+result.jsondata["id"].asString():"已撤销开票申请 #"+input;
                }else{
                const auto idem=digest(sub+ver+value);
                UEAdminAPI::utils::HttpResult order;
                if(kind=="buy" || kind=="addon")
                    order=co_await BillService::CreateAddonOrder(uid,q.sku,q.channel,idem,q.team,q.cents);
                else
                    order=co_await BillService::CreateOrder(uid,q.cents,q.channel,idem);
                if(order.code!=0 || order.jsondata["orderNo"].asString().empty())
                    co_return reply("下单未确认，请先用 /recent 核实订单，勿重复提交。");
                auto no=order.jsondata["orderNo"].asString();
                text="待支付订单 "+no+"，"+yuan(q.cents)+"，截止 "+order.jsondata["expireAt"].asString()+
                    (q.channel==9?"。模拟环境，不会真实扣款。":"。请核对金额，官方付款二维码 "+q.qrOrigin+"/api/bill/qr/"+no);
                }
            } else text="操作已完成";
        }
        else co_return reply("未开放或未授权此操作");
        if(direct){
            if(db->execSqlSync("select 1 from bot_grant where subject=$1 and version=$2 and active and expires>now()",sub,ver).empty())
                co_return reply("授权已失效");
            done();
            co_return reply(text,true);
        }
        auto live=db->execSqlSync("update bot_grant set result=case when channel='irc' then $1::text end,"
            "result_until=now()+interval '2 minutes' where subject=$2 and version=$3 and active and expires>now() returning channel",
            text,sub,ver);
        if(live.empty()) co_return reply("授权已失效");
        done();
        co_return reply(channel=="irc" && op!="confirm" ? "请在授权浏览器查看结果（2 分钟内有效）" : text,true);
    }catch(...){co_return reply("服务暂不可用");}
}

