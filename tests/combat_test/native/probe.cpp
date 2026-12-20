#include <Windows.h>
#include <shellapi.h>
#include <io.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <set>
#include <mutex>
#include <Mod/CppUserModBase.hpp>
#include "types.hpp"
#include "multiplayer_menu.hpp"
#include "server_save_game.hpp"
// Keep the driver in a separate target. Reuse the real bridge and Session.
#define private public
#include "game_bridge.hpp"
#undef private
#include "combat_bridge.inc"
#include "pair_ipc.hpp"

namespace {
using namespace abyss;
using namespace RC::Unreal;
using std::to_string;
namespace fs=std::filesystem;
#include "plan.hpp"
constexpr auto Host=combat_ipc::Host, Guest=combat_ipc::Guest;
constexpr auto seedName=L"AbyssMP_123456_654321_112233.sav";
std::mutex logMutex;
std::ofstream output;
void report(const char* text){
    std::lock_guard guard(logMutex);
    if(output.is_open())output<<text<<std::endl;
}
enum class Step:std::uint32_t { prepared, request, approved, hosted, ready, start, finish, advance, ack, cancel, staged, bound, withdraw, withdrawn };
struct Command {
    Step step{};
    std::uint32_t index{}, request{};
    MapId map{};
    ULONGLONG at{};
};

struct Drive {
    combat_ipc::Link link;
    Session session;
    GameBridge bridge{report};
    fs::path profile, seed, copy, directory;
    std::wstring slot;
    std::string seedHash, digest, reason, triggers;
    bool guest{},baseline{},joined{},done{},active{},busy{},observing{},announced{};
    bool peerPrepared{},asked{},approved{},hosted{},ready{},peerReady{},peerDone{},released{},acknowledged{};
    bool peerStaged{};
    unsigned index{};
    DWORD thread{};
    std::vector<Case> plan;
    Case spec;
    enum class Phase {title,load,authorize,travel,arrival,play,drain,advance,complete};
    Phase phase=Phase::title;
    ULONGLONG due{},deadline{},startAt{},nextFrame{},nextBurst{},burstUntil{},nextNet{},caseAt{};
    FWeakObjectPtr previousPawn,localPawn,retiredPawn;
    std::ofstream events,effectsLog;
    unsigned requested{},saved{};
    std::vector<fs::path> images;
    const char* role()const{return baseline?"baseline":guest?"client":"host";}
    bool running()const{return startAt && GetTickCount64()>=startAt && phase==Phase::play;}
    ULONGLONG relative_to_start(ULONGLONG at)const{return startAt&&at>startAt?at-startAt:0;}
    ULONGLONG elapsed()const{return relative_to_start(GetTickCount64());}
    bool safe_seed()const{
        return combat_ipc::profile_path()==profile && seed==profile/L"Saved/SaveGames"/seedName &&
            combat_ipc::sha256_file(seed)==seedHash;
    }
    void next(Phase p,ULONGLONG delay,ULONGLONG timeout){
        phase=p;due=GetTickCount64()+delay;deadline=due+timeout;
    }
    void log_row(std::ofstream& file,std::string_view kind,const std::string& fields,bool image){
        if(!file.is_open())return;
        const auto at=GetTickCount64(),dt=relative_to_start(at);
        const bool playing=startAt&&at>=startAt&&phase==Phase::play;
        file<<"{\"event\":"<<jsonq(kind)<<",\"role\":"<<jsonq(role())<<",\"t_ms\":"<<dt
            <<",\"clock_ms\":"<<at<<",\"run_phase\":"<<jsonq(playing?(dt>=spec.duration_ms?"postcombat":"active"):startAt?"waiting":"setup");
        if(!fields.empty())file<<','<<fields;
        file<<"}\n";
        if(image && observing && !spec.compact && triggers.size()<520) {
            if(!triggers.empty())triggers+=",";
            triggers+=kind;
        }
    }
    void record(std::string_view kind,std::string fields={},bool image=false){log_row(events,kind,fields,image);}
    void write_effect(std::string_view kind,std::string fields={},bool image=false){log_row(effectsLog,kind,fields,image);}
    void reject(std::string why){
        if(reason.empty()){
            reason=std::move(why);
            record("incomplete","\"reason\":"+jsonq(reason));
        }
    }

#include "stock.inc"
#include "capture.inc"
#include "encounter.inc"
#include "arena_spawn.inc"
#include "arena_companions.inc"
#include "arena_actions.inc"
#include "controls.inc"
#include "observe.inc"
#include "melee.inc"
#include "effects.inc"

    bool initialize(){
        const auto scope=combat_ipc::detail::launch_scope();
        if(!scope)return false;
        profile=scope->profile;guest=scope->guest;
        baseline=wcsstr(GetCommandLineW(),L"-AbyssCombatBaseline")!=nullptr;
        auto wd=scope->binary(guest);
        if((guest&&baseline)||!combat_ipc::detail::same_image(GetCurrentProcess(),wd/combat_ipc::detail::Shipping)||
           !combat_ipc::detail::plain_dir(profile/"evidence")||
           !combat_ipc::detail::plain_dir(wd/L"Mods/AbyssTitleProbe"))return false;
        output.open(wd/L"Mods/AbyssTitleProbe/probe.log",std::ios::out|std::ios::trunc);
        if(!output)return false;
        digest=combat_ipc::sha256_file(profile/"plan.tsv");
        if(digest.empty())return false;
        plan=read_plan(profile/"plan.tsv");
        if(!baseline&&!link.start(profile,"combat",digest))return false;
        seed=profile/L"Saved/SaveGames"/seedName;
        seedHash=combat_ipc::sha256_file(seed);
        std::array<wchar_t,1024> env{};
        auto size=GetEnvironmentVariableW(L"LOCALAPPDATA",env.data(),DWORD(env.size()));
        if(!size||size>=env.size()||fs::path(env.data())!=profile/L"AppData/Local"||
           !combat_ipc::detail::plain_dir(fs::path(env.data()))||seedHash.empty()||!safe_seed())return false;
        if (!prepare_copy()) return false;
        next(Phase::title,0,180000);
        return true;
    }
    bool prepare_copy() {
        // Reusing a server slot skips the native load. Give each mode a fresh
        // matching save, keeping previous trial data in its own disposable slot.
        if (!safe_seed() || index>=plan.size()) return false;
        slot=server_save_slot(guest?76543211:76543210,76543210,120801+index);
        copy=seed.parent_path()/(slot+L".sav");
        return !slot.empty() && CopyFileW(seed.c_str(),copy.c_str(),TRUE) &&
               combat_ipc::sha256_file(copy)==seedHash;
    }
    void begin_case(){
        spec=plan.at(index);
        peerStaged=false;arena_reset();
        directory=profile/"evidence"/spec.key;
        if(!fs::create_directory(directory)||!fs::create_directory(directory/"frames")||
           !fs::create_directory(directory/"snapshots"))throw std::runtime_error("existing case");
        events.open(directory/"events.jsonl");effectsLog.open(directory/"effects.jsonl");
        if(!events||!effectsLog)throw std::runtime_error("evidence output");
        reason.clear();triggers.clear();requested=saved=0;images.clear();
        video_pending.clear();video_next=video_at=0;
        startAt=nextFrame=nextBurst=burstUntil=nextNet=0;
        caseAt=GetTickCount64();asked=approved=hosted=ready=peerReady=peerPrepared=peerDone=released=acknowledged=announced=false;
        localPawn=FWeakObjectPtr{};observing=false;
        stoodAttempt=returned=finishedHit=false;refillCheck=0;encounter_reset();observe_reset();effects_reset();
        next(Phase::authorize,0,100000);
        record("case","\"key\":"+jsonq(spec.key)+",\"seed\":"+to_string(spec.seed)+
               ",\"engine_seed\":0,\"plan_sha256\":"+jsonq(digest)+",\"seed_sha256\":"+jsonq(seedHash));
        report(("CASE "+spec.key+" "+role()).c_str());
        if(!baseline)send(Step::prepared);
    }
    std::string request_meta()const{
        return "\"origin\":"+jsonq(spec.origin)+",\"request_id\":"+to_string(spec.request)+
            ",\"map\":"+to_string(spec.level)+",\"mob\":"+jsonq(spec.mob)+",\"seed\":"+to_string(spec.seed);
    }
    void send(Step step,ULONGLONG at=0){
        if(!baseline&&(!link.send(Command{step,index,spec.request,spec.map,at})||!link.pump(session)))
            throw std::runtime_error(link.error());
    }
    void pump(){
        if(baseline)return;
        if(!link.pump(session))throw std::runtime_error(link.error());
        Command c;
        while(link.take(c)){
            if(c.index!=index||c.request!=spec.request||c.map!=spec.map)throw std::runtime_error("unexpected case or spawn request");
            switch(c.step){
            case Step::prepared:peerPrepared=true;break;
            case Step::request:
                if(guest||spec.origin!="client"||asked||approved)throw std::runtime_error("invalid spawn intent");
                asked=true;record("request_received",request_meta());break;
            case Step::approved:
                if(!guest||approved)throw std::runtime_error("invalid authorization");
                approved=true;record("spawn_approved",request_meta());break;
            case Step::hosted:if(!guest)throw std::runtime_error("guest cannot host");hosted=true;break;
            case Step::ready:peerReady=true;break;
            case Step::staged:
                if(!spec.arena()||!approved||peerStaged)throw std::runtime_error("invalid staging barrier");
                peerStaged=true;break;
            case Step::bound:
                if(!guest||!spec.arena()||!peerStaged||arena_.ids||!std::uint32_t(c.at)||
                   (bool(c.at>>32)!=(arena_count()==2)))throw std::runtime_error("invalid arena binding");
                arena_.ids=c.at;break;
            case Step::withdraw:
                if(!guest||spec.scenario!="arena_party"||!ready||startAt||c.at||watch_.request)
                    throw std::runtime_error("unexpected spectator request");
                watch_.request=true;break;
            case Step::withdrawn:
                if(guest||spec.scenario!="arena_party"||!watch_.request||startAt||c.at||watch_.ack)
                    throw std::runtime_error("unexpected spectator acknowledgment");
                watch_.ack=true;break;
            case Step::start:
                if(!guest||!ready||startAt||!c.at)throw std::runtime_error("bad encounter barrier");
                startAt=c.at;break;
            case Step::cancel:reject("peer reported incomplete");break;
            case Step::finish:peerDone=true;break;
            case Step::advance:
                if(!guest||!peerDone)throw std::runtime_error("out of order barrier");
                released=true;return;
            case Step::ack:
                if(guest||!released)throw std::runtime_error("unexpected acknowledgment");
                acknowledged=true;return;
            }
        }
    }
    void end_case(){
        observing=false;effects_finish();
        for(const auto& file:images)if(capture_ready(file))++saved;
        if((!spec.compact&&!requested)||(spec.visual&&saved!=requested))reject("missing evidence");
        if(!safe_seed())throw std::runtime_error("original seed changed");
        events.flush();effectsLog.flush();
        if(!events||!effectsLog)throw std::runtime_error("write failure");
        events.close();effectsLog.close();
        std::ofstream out(directory/"result.json");
        out<<"{\"key\":"<<jsonq(spec.key)<<",\"role\":"<<jsonq(role())
           <<",\"status\":"<<jsonq(reason.empty()?"completed":"incomplete")
           <<",\"reason\":"<<jsonq(reason)<<",\"authority\":"<<jsonq(baseline?"baseline":"host")
           <<",\"duration_ms\":"<<elapsed()<<",\"start_clock_ms\":"<<startAt
           <<",\"seed\":"<<spec.seed<<",\"snapshots\":"<<requested
           <<",\"frames_requested\":"<<(spec.visual?requested:0)<<",\"frames_saved\":"<<saved<<"}\n";
        out.flush();if(!out)throw std::runtime_error("result output");
        report(("END "+spec.key+" frames="+to_string(saved)+" "+reason).c_str());
    }
    void sample(AActor* pawn,UWorld* world,ULONGLONG now,bool last=false){
        if(!observing||!usable(pawn)||pawn->GetWorld()!=world)return;
        if(triggers.empty()&&!last&&now<nextFrame&&!(now<burstUntil&&now>=nextBurst))return;
        if(now>=nextFrame)nextFrame=now+spec.interval_ms;
        if(!triggers.empty())burstUntil=now+450;
        nextBurst=now+150;
        std::string why=triggers.empty()?(last?"end":"interval"):std::exchange(triggers,{});
        char name[48];std::snprintf(name,sizeof(name),"frame_%06u",++requested);
        const fs::path image=directory/"frames"/(std::string(name)+".png");
        const auto capture_at=GetTickCount64();
        const auto relative=relative_to_start(capture_at);
        const auto entities=world_entities(pawn,world);
        const auto effects=effects_snapshot();
        const auto finished_at=GetTickCount64();
        std::ofstream file(directory/"snapshots"/(std::string(name)+".json"),std::ios::binary);
        file<<"{\"role\":"<<jsonq(role())<<",\"frame\":"<<jsonq(name)<<",\"t_ms\":"<<relative
            <<",\"clock_ms\":"<<capture_at<<",\"tick_ms\":"<<now<<",\"end_clock_ms\":"<<finished_at
            <<",\"event\":"<<jsonq(why)<<",\"entities\":"<<entities<<",\"effects\":"<<effects<<"}\n";
        file.flush();
        if(!file)throw std::runtime_error("snapshot output");
        bool ok=spec.visual&&capture(pawn,image);
        if(ok)images.push_back(image);
        record("capture","\"frame\":"+jsonq(name)+",\"reason\":"+jsonq(why)+",\"requested\":"+(ok?"true":"false"));
        events.flush();effectsLog.flush();
    }
    void fail(const std::string& why){
        if(done)return;
        if(spec.arena() && thread==GetCurrentThreadId())arena_release();
        done=true;observing=false;
        if(events.is_open()){reject(why);events.flush();effectsLog.flush();}
        report(("FAIL: "+why).c_str());
    }
    void event(UObject* o,UFunction* f,void* frame,bool after){
        if(!active||!observing||done||!f||!o||thread!=GetCurrentThreadId()||busy)return;
        busy=true;
        try{
            if(!after && spec.scenario=="arena_party") watch_damage(o,f,frame);
            melee_witness(o,f,frame,after);observe_event(o,f,frame,after);if(!spec.compact||after)effects_event(o,f,frame,after);
        }
        catch(...){reject("event observation error");}
        busy=false;
    }
#include "driver.inc"
};

class PairedGame final:public RC::CppUserModBase{
    std::shared_ptr<Drive> drive=std::make_shared<Drive>();
public:
    PairedGame(){ModName=STR("AbyssTitleProbe");ModVersion=STR("1.0");}
    ~PairedGame() override{
        try { if (drive->thread==GetCurrentThreadId()) drive->watch_release(); }
        catch (...) { report("FAIL: spectator cleanup exception"); }
        drive->active=false;drive->bridge.stop();
        std::lock_guard lock(logMutex);output.close();
    }
    void on_unreal_init()override{
        try{
            auto td=drive;
            if(!td->initialize())return td->fail("scope, seed, or plan validation failed");
            td->bridge.start();
            auto begin=Hook::RegisterBeginPlayPostCallback([td](auto&,AActor* actor){
                if(!td->done&&td->approved&&td->thread==GetCurrentThreadId()&&!td->busy){
                    td->busy=true;
                    try{td->encounter_begin(actor);if(td->observing&&!td->spec.compact)td->effects_begin(actor);}catch(...){td->reject("effect begin failure");}
                    td->busy=false;
                }
            },Hook::FCallbackOptions{false,false,L"CombatTest",L"Track native child actors"});
            auto observer=Hook::RegisterProcessEventPostCallback([td](auto&,UObject* o,UFunction* f,void* args){
                try{td->event(o,f,args,true);}catch(...){td->fail("post observer exception");}
            },Hook::FCallbackOptions{false,false,L"CombatTest",L"Observe stock contact"});
            auto before=Hook::RegisterProcessEventPreCallback([td](auto&,UObject* o,UFunction* f,void* args){
                try{td->event(o,f,args,false);}catch(...){td->fail("pre observer exception");}
            },Hook::FCallbackOptions{false,false,L"CombatTest",L"Observe local guest health"});
            auto tick=Hook::RegisterEngineTickPostCallback([td](auto&,UEngine*,float,bool){
                try{td->tick();}catch(const std::exception& ex){td->fail(ex.what());}catch(...){td->fail("tick exception");}
            },Hook::FCallbackOptions{false,false,L"CombatTest",L"Advance the two-game stock encounter"});
            if(begin==Hook::ERROR_ID||observer==Hook::ERROR_ID||before==Hook::ERROR_ID||tick==Hook::ERROR_ID)return td->fail("register");
            td->active=true;
            report("Title travel probe ready");
        }catch(...){report("FAIL: guarded initialization exception");}
    }
};
}
extern "C" __declspec(dllexport) RC::CppUserModBase* start_mod(){return new PairedGame;}
extern "C" __declspec(dllexport) void uninstall_mod(RC::CppUserModBase* mod){delete mod;}
