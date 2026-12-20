#pragma once
// Parse the same local TSV on both machines. No peer supplies an actor class,
// save path, transform or console command. The handshake covers the entire plan.
struct Site {
    std::string mob, kind, spawn, mesh;
    int stock_id{}, supporter_id{};
    std::wstring class_path, placement, gate, remote_gate;
    Pose spawn_pose{}, approach{};
    bool valid{};
};
struct Case {
    std::string key, mob, scenario, origin, group;
    unsigned seed{}, duration_ms{}, interval_ms{};
    MapId map{};
    int level{};
    Site primary,secondary;
    std::uint32_t request{};
    bool visual{},compact{},video{};
    bool arena() const { return scenario=="arena" || scenario=="arena_party"; }
};

std::string jsonq(std::string_view v) {
    std::string out="\"";
    for (unsigned char c:v) {
        if (c=='"'||c=='\\') out+='\\';
        if (c<32) {
            constexpr char hex[]="0123456789abcdef";
            out+="\\u00";out+=hex[c>>4];out+=hex[c&15];
        } else out+=static_cast<char>(c);
    }
    return out+'"';
}

std::vector<Case> read_plan(const fs::path& path) {
    std::vector<Case> plan;
    std::ifstream in(path);
    std::set<std::string> names;
    std::string row;
    while (std::getline(in,row)) {
        std::istringstream line(row);
        auto field=[&] {
            std::string s;
            if(!std::getline(line,s,'\t')||s.size()>500||!std::ranges::all_of(s,[](unsigned char c){return c>=32&&c<127;}))
                throw std::runtime_error("invalid encounter field");
            return s=="-" ? std::string{} : s;
        };
        auto wide=[&]{auto s=field();return std::wstring(s.begin(),s.end());};
        auto number=[&]{
            auto s=field(); size_t count{};
            auto value=std::stoull(s,&count);
            if(count!=s.size()||s.front()=='-')throw std::runtime_error("invalid encounter number");
            return value;
        };
        auto pose=[&]{
            Pose p;
            for(auto* part:{&p.x,&p.y,&p.z,&p.yaw})*part=std::stof(field());
            if(!finite(p)||std::abs(p.yaw)>360.f)throw std::runtime_error("invalid pose");
            return p;
        };
        auto site=[&] {
            Site s;
            s.mob=field();s.kind=field();s.spawn=field();
            s.stock_id=static_cast<int>(number());s.supporter_id=static_cast<int>(number());
            s.class_path=wide();s.mesh=field();s.placement=wide();s.gate=wide();s.remote_gate=wide();
            s.spawn_pose=pose();s.approach=pose();
            s.valid=!s.mob.empty()&&s.class_path.starts_with(L"/Game/MadeInAbyss/");
            return s;
        };
        Case c;
        c.key=field();c.mob=field();c.scenario=field();c.origin=field();c.group=field();
        c.level=static_cast<int>(number());c.map=number();
        c.seed=static_cast<unsigned>(number());c.duration_ms=static_cast<unsigned>(number());
        c.interval_ms=static_cast<unsigned>(number());c.request=static_cast<unsigned>(number());
        const auto policy=field();
        c.video=c.arena() && (policy=="summary-video" || policy=="telemetry-video");
        c.compact=c.arena() && (policy=="summary" || policy=="summary-video");
        if(!c.compact && !c.video && policy!="telemetry" && policy!="visual")throw std::runtime_error("unknown evidence mode");
        c.visual=policy=="visual";
        c.primary=site();c.secondary=site();
        if (c.arena() && (c.origin!="host" || (c.primary.kind!="enemy_fauna" && c.primary.kind!="plant_hazard") ||
            (c.secondary.valid && (c.secondary.class_path!=c.primary.class_path ||
              c.secondary.mesh!=c.primary.mesh || c.secondary.placement==c.primary.placement))))
            throw std::runtime_error("invalid arena pair");
        if(c.key.empty()||c.key.size()>78||!names.insert(c.key).second||
           c.key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=c.key.npos||
           !c.primary.valid||c.mob!=c.primary.mob||!c.map||!c.request||c.level<1||c.level>80||c.level==27||c.level==36||
           (c.origin!="host"&&c.origin!="client")||(c.group!="solo"&&c.group!="mixed")||
           c.secondary.valid!=(c.group=="mixed")||c.duration_ms<3000||c.duration_ms>180000||
           c.interval_ms<125||c.interval_ms>10000||plan.size()>=256||line.peek()!=EOF)
            throw std::runtime_error("unsafe or unresolved case");
        plan.push_back(std::move(c));
    }
    if(plan.empty())throw std::runtime_error("empty batch");
    return plan;
}
