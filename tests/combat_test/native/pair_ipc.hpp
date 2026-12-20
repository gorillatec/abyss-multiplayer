#pragma once
// Local gameplay and test control transport. Both endpoints run the same DLL from independent copies.
#include <Windows.h>
#include <shellapi.h>
#include <bcrypt.h>
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>
#include "session.hpp"
#pragma comment(lib,"advapi32.lib")
#pragma comment(lib,"shell32.lib")
#pragma comment(lib,"user32.lib")
#pragma comment(lib,"bcrypt.lib")
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace combat_ipc {
namespace fs=std::filesystem;
inline constexpr abyss::PeerId Host=654321,Guest=123456;
namespace detail {
inline constexpr std::wstring_view Root = COMBAT_SCRATCH L"/combat-";
inline constexpr auto Binaries=L"Game/MadeInAbyss-BSFD/Binaries/Win64";
inline constexpr auto Shipping=L"MadeInAbyss-Win64-Shipping.exe";
inline constexpr auto Probe=L"Mods/AbyssTitleProbe/dlls/main.dll";
struct Scope {
    fs::path run,profile;
    std::string nonce;
    bool guest{};
    fs::path binary(bool forGuest)const{return run/(forGuest?L"guest":L"desktop")/Binaries;}
};
inline bool hex(std::string_view s,size_t length) {
    return s.size()==length && std::all_of(s.begin(),s.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
inline std::optional<Scope> parse(std::wstring_view raw) {
    if(!raw.empty()&&raw.back()==L'/')raw.remove_suffix(1);
    if(!raw.starts_with(Root)||raw.size()<=Root.size()+32)return {};
    const auto tail=raw.substr(Root.size()+32);
    if(tail!=L"/desktop/Profile" && tail!=L"/guest/GuestProfile")return {};
    const auto id=raw.substr(Root.size(),32);
    std::string nonce;nonce.reserve(32);
    for(auto c:id){if(c>127)return {};nonce.push_back(static_cast<char>(c));}
    if(!hex(nonce,32))return {};
    return Scope{fs::path(raw.substr(0,Root.size()+32)),fs::path(raw),nonce,tail==L"/guest/GuestProfile"};
}
struct Handle {
    HANDLE h{nullptr};
    Handle()=default;
    explicit Handle(HANDLE x):h(x){}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    ~Handle(){reset();}
    explicit operator bool()const{return h&&h!=INVALID_HANDLE_VALUE;}
    void reset(HANDLE x=nullptr){if(*this)CloseHandle(h);h=x;}
};
inline bool plain_dir(fs::path dir){
    if(!dir.is_absolute())return false;
    for(;dir!=dir.root_path();dir=dir.parent_path()){
        DWORD a=GetFileAttributesW(dir.c_str());
        if(a==INVALID_FILE_ATTRIBUTES||!(a&FILE_ATTRIBUTE_DIRECTORY)||(a&FILE_ATTRIBUTE_REPARSE_POINT))return false;
    }
    return true;
}
inline bool single_file(HANDLE file,const fs::path& p){
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(file,&info)||info.nNumberOfLinks!=1||
       info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)||GetFileType(file)!=FILE_TYPE_DISK)return false;
    std::array<wchar_t,1024> buf{};
    DWORD n=GetFinalPathNameByHandleW(file,buf.data(),DWORD(buf.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(!n||n>=buf.size())return false;
    const auto expected=L"\\\\?\\"+fs::path(p).make_preferred().wstring();
    return !_wcsicmp(expected.c_str(),buf.data());
}
inline bool plain_file(const fs::path& p){
    Handle f(CreateFileW(p.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    return f&&plain_dir(p.parent_path())&&single_file(f.h,p);
}
inline std::string sha(const fs::path& p){
    Handle f(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!f||!plain_dir(p.parent_path())||!single_file(f.h,p))return {};
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(f.h,&size)||size.QuadPart<=0||size.QuadPart>64*1024*1024)return {};
    std::vector<unsigned char> data(size_t(size.QuadPart));DWORD n{};
    if(!ReadFile(f.h,data.data(),DWORD(data.size()),&n,nullptr)||n!=data.size())return {};
    std::array<unsigned char,32> result{};
    if(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,data.data(),n,result.data(),DWORD(result.size()))!=0)return {};
    constexpr auto digits="0123456789abcdef";
    std::string out;out.reserve(64);
    for(auto c:result){out+=digits[c>>4];out+=digits[c&15];}
    return out;
}
inline std::wstring desktop_name(HDESK desk){
    std::array<wchar_t,128> name{};DWORD used{};
    if(!desk||!GetUserObjectInformationW(desk,UOI_NAME,name.data(),DWORD(sizeof(name)),&used)||used>sizeof(name))return {};
    return name.data();
}
inline bool private_desktop(const Scope& scope){
    std::wstring expected=L"AbyssMP_"+std::wstring(scope.nonce.begin(),scope.nonce.end());
    if(desktop_name(GetThreadDesktop(GetCurrentThreadId()))!=expected)return false;
    auto* input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if(!input)return false;
    auto active=desktop_name(input);CloseDesktop(input);
    return !active.empty()&&active!=expected;
}
inline std::optional<Scope> launch_scope(){
    int n{};auto args=CommandLineToArgvW(GetCommandLineW(),&n);
    if(!args)return {};
    int noSteam{},save{},run{},paths{};
    std::optional<Scope> scope;
    for(int i=1;i<n;++i){
        const std::wstring_view a(args[i]);
        if(!_wcsicmp(args[i],L"-NoSteam"))++noSteam;
        if(!_wcsicmp(args[i],L"-SaveToUserDir"))++save;
        if(!_wcsicmp(args[i],L"-AbyssTitleTravelProbe"))++run;
        if(!_wcsnicmp(args[i],L"-UserDir=",9)){++paths;scope=parse(a.substr(9));}
    }
    LocalFree(args);
    if(noSteam!=1||save!=1||run!=1||paths!=1||!scope||!plain_dir(scope->profile/L"Saved/SaveGames")||!private_desktop(*scope))return {};
    return scope;
}
inline bool same_image(HANDLE process,const fs::path& expected){
    std::array<wchar_t,1024> path{};DWORD n=DWORD(path.size());
    BOOL inJob=FALSE;
    return QueryFullProcessImageNameW(process,0,path.data(),&n)&&n>0&&n<path.size()&&
        !_wcsicmp(path.data(),fs::path(expected).make_preferred().c_str())&&plain_file(expected)&&
        IsProcessInJob(process,nullptr,&inJob)&&inJob;
}
inline bool valid_channel(std::string_view channel){
    return !channel.empty()&&channel.size()<=24&&std::all_of(channel.begin(),channel.end(),[](char c){
        return (c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-';
    });
}
inline HANDLE create(const wchar_t* path) {
    Handle token;
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token.h))return INVALID_HANDLE_VALUE;
    DWORD size{};
    GetTokenInformation(token.h,TokenUser,nullptr,0,&size);
    if(!size||size>8192)return INVALID_HANDLE_VALUE;
    std::vector<unsigned char> data(size);
    if(!GetTokenInformation(token.h,TokenUser,data.data(),size,&size))return INVALID_HANDLE_VALUE;
    auto* sid=reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid;
    alignas(ACL) std::array<BYTE,512> bytes{};
    auto* acl=reinterpret_cast<ACL*>(bytes.data());
    SECURITY_DESCRIPTOR sd{};
    if(!IsValidSid(sid)||!InitializeAcl(acl,DWORD(bytes.size()),ACL_REVISION)||
       !AddAccessAllowedAce(acl,ACL_REVISION,FILE_GENERIC_READ|FILE_GENERIC_WRITE,sid)||
       !InitializeSecurityDescriptor(&sd,SECURITY_DESCRIPTOR_REVISION)||!SetSecurityDescriptorDacl(&sd,TRUE,acl,FALSE))return INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa{sizeof(sa),&sd,FALSE};
    return CreateNamedPipeW(path,PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE,
         PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_NOWAIT|PIPE_REJECT_REMOTE_CLIENTS,1,1024*1024,1024*1024,0,&sa);
}
struct Header{std::uint32_t magic,seq,kind,size;};
inline constexpr std::uint32_t Magic=0x34525041,Hello=1,Control=2,Fast=3,Reliable=4;
inline constexpr size_t Limit=abyss::MaxHostLootPayload+256;
struct Signal{std::uint32_t used{};std::array<unsigned char,256> data{};};
inline bool valid(Header h,size_t bytes,std::uint32_t expected){
    if(h.magic!=Magic||!expected||h.seq!=expected||h.size==0||h.size>Limit||h.size+sizeof(Header)!=bytes)return false;
    return (h.kind==Hello&&h.seq==1&&h.size<=256)||(h.seq>1&&((h.kind==Control&&h.size<=256)||h.kind==Fast||h.kind==Reliable));
}
}

inline std::optional<fs::path> profile_path(){
    auto scope=detail::launch_scope();
    return scope?std::optional<fs::path>(scope->profile):std::nullopt;
}
inline std::string sha256_file(const fs::path& p){return detail::sha(p);}

class Link {
    detail::Handle pipe_,other_;
    detail::Scope scope_;
    std::wstring path_;
    std::string digest_,module_,channel_,fault_;
    DWORD pid_{};
    ULONGLONG opened_{},next_check_{};
    std::uint32_t sent_{},read_{};
    std::uint64_t reliable_bytes_{}, motion_bytes_{};
    std::deque<detail::Signal> inbox_,outbox_;
    std::vector<unsigned char> buf_=std::vector<unsigned char>(detail::Limit+sizeof(detail::Header));
    bool active_{};
    bool fail(const char* reason){if(fault_.empty())fault_=reason;active_=false;pipe_.reset();other_.reset();return false;}
    bool alive()const{return other_&&WaitForSingleObject(other_.h,0)==WAIT_TIMEOUT;}
    std::string hello(bool own)const{
        return "combat_ipc/1|"+scope_.nonce+"|"+channel_+"|"+digest_+"|"+module_+"|"+
               std::to_string(own?GetCurrentProcessId():pid_)+"|"+((own?guest():!guest())?"guest":"desktop");
    }
    bool connect_endpoint(){
        if(guest()){
            pipe_.reset(CreateFileW(path_.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
                       SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
            if(!pipe_){
                DWORD code=GetLastError();
                if(code==ERROR_FILE_NOT_FOUND||code==ERROR_PIPE_BUSY)return false;
                return fail("client pipe open");
            }
            DWORD mode=PIPE_READMODE_MESSAGE|PIPE_NOWAIT;
            if(!SetNamedPipeHandleState(pipe_.h,&mode,nullptr,nullptr))return fail("client pipe mode");
        }else{
            if(!ConnectNamedPipe(pipe_.h,nullptr)){
                DWORD code=GetLastError();
                if(code==ERROR_PIPE_LISTENING)return false;
                if(code!=ERROR_PIPE_CONNECTED)return fail("host pipe connect");
            }
        }
        ULONG peer{};
        if(!(guest()?GetNamedPipeServerProcessId(pipe_.h,&peer):GetNamedPipeClientProcessId(pipe_.h,&peer))||
             !peer||peer==GetCurrentProcessId())return fail("peer pid");
        other_.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,peer));
        DWORD ownSession{},otherSession{};
        if(!alive()||!ProcessIdToSessionId(GetCurrentProcessId(),&ownSession)||!ProcessIdToSessionId(peer,&otherSession)||
           ownSession!=otherSession||!detail::same_image(other_.h,scope_.binary(!guest())/detail::Shipping))return fail("peer image or lifetime");
        pid_=peer;
        return true;
    }
    bool write(std::uint32_t kind,const void* data,size_t n){
        if(!pipe_||!alive()||!data||!n||n>detail::Limit||sent_==UINT32_MAX)return fail("invalid frame or closed peer");
        detail::Header h{detail::Magic,sent_+1,kind,std::uint32_t(n)};
        if(!detail::valid(h,sizeof(h)+n,h.seq))return fail("invalid outbound envelope");
        std::memcpy(buf_.data(),&h,sizeof(h));std::memcpy(buf_.data()+sizeof(h),data,n);
        DWORD used{};
        if(!WriteFile(pipe_.h,buf_.data(),DWORD(sizeof(h)+n),&used,nullptr))return fail("pipe write");
        if(!used)return false; // PIPE_NOWAIT message writes are all or nothing. Keep the packet queued.
        if(used!=sizeof(h)+n)return fail("short pipe write");
        ++sent_;
        return true;
    }
    bool receive(detail::Header& h){
        DWORD available{};
        if(!pipe_||!alive()||!PeekNamedPipe(pipe_.h,nullptr,0,nullptr,&available,nullptr))return fail("pipe disconnected");
        if(!available)return false;
        DWORD got{};
        if(!ReadFile(pipe_.h,buf_.data(),DWORD(buf_.size()),&got,nullptr)||got<sizeof(h))return fail("short pipe frame");
        std::memcpy(&h,buf_.data(),sizeof(h));
        if(!detail::valid(h,got,read_+1))return fail("invalid inbound envelope");
        ++read_;
        return true;
    }
public:
    Link()=default;
    Link(const Link&)=delete;
    Link& operator=(const Link&)=delete;
    bool start(const fs::path& profile,std::string_view channel,std::string_view digest){
        if(opened_||failed()||!detail::valid_channel(channel)||!detail::hex(digest,64))return fail("invalid pair identity");
        const auto permitted=detail::launch_scope();
        if(!permitted||permitted->profile!=profile)return fail("profile or desktop scope");
        scope_=*permitted;
        digest_=digest;channel_=channel;
        const auto wd=scope_.binary(guest());
        if(!detail::same_image(GetCurrentProcess(),wd/detail::Shipping))return fail("local image or job scope");
        std::array<wchar_t,1024> file{};
        const auto n=GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase),file.data(),DWORD(file.size()));
        const auto expected=wd/detail::Probe;
        if(!n||n>=file.size()||_wcsicmp(file.data(),fs::path(expected).make_preferred().c_str())||
           (module_=detail::sha(expected)).empty())return fail("probe location or digest");
        path_=L"\\\\.\\pipe\\AbyssCombat_"+std::wstring(scope_.nonce.begin(),scope_.nonce.end())+
           L"_"+std::wstring(channel.begin(),channel.end());
        if(!guest()){
            pipe_.reset(detail::create(path_.c_str()));
            if(!pipe_)return fail("host pipe create");
        }
        opened_=GetTickCount64();return true;
    }
    bool ready(){
        using namespace detail;
        if(failed()||!opened_)return false;
        auto now=GetTickCount64();
        if(now>=next_check_){if(!private_desktop(scope_))return fail("private desktop changed");next_check_=now+1000;}
        if(active_)return alive()||fail("peer ended");
        if(now-opened_>180000)return fail("peer hello timeout");
        if(!pid_&&!connect_endpoint())return false;
        if(!sent_){const auto greeting=hello(true);if(!write(Hello,greeting.data(),greeting.size()))return false;}
        Header h{};
        if(!receive(h))return false;
        if(h.kind!=Hello||hello(false)!=std::string_view(reinterpret_cast<char*>(buf_.data()+sizeof(h)),h.size))
            return fail("peer hello mismatch");
        active_=true;return true;
    }
    template<class Endpoint> bool pump(Endpoint& session){
        using namespace detail;
        if(!ready())return failed()?false:fail("session before handshake");
        const auto remote=guest()?Host:Guest;
        for(int i=0;i<256;++i){
            Header h{};
            if(!receive(h))break;
            const auto* bytes=buf_.data()+sizeof(h);
            if(h.kind==Control){
                if(inbox_.size()>=64)return fail("control overflow");
                auto& item=inbox_.emplace_back();item.used=h.size;std::memcpy(item.data.data(),bytes,h.size);
            }else if(h.kind==Reliable||h.kind==Fast)session.on_message(remote,bytes,h.size,h.kind==Reliable);
            else return fail("unexpected handshake");
        }
        if(failed()||session.overflowed())return fail("session overflow");
        for(int i=0;i<256;++i){
            const auto* packet=session.next_packet();
            if(!packet)break;
            if(packet->peer!=remote)return fail("unexpected Session recipient");
            if(!write(packet->reliable?Reliable:Fast,packet->bytes.data(),packet->bytes.size()))return !failed();
            (packet->reliable?reliable_bytes_:motion_bytes_)+=packet->bytes.size();
            session.finish_packet();
        }
        while(!outbox_.empty()){
            auto& item=outbox_.front();
            if(!write(Control,item.data.data(),item.used))return !failed();
            outbox_.pop_front();
        }
        return !failed();
    }
    template<class T> bool send(const T& value){
        static_assert(std::is_trivially_copyable_v<T>&&!std::is_pointer_v<T>&&sizeof(T)<=256);
        if(!active_||failed()||outbox_.size()>=64)return fail("invalid control queue");
        auto& item=outbox_.emplace_back();item.used=sizeof(T);std::memcpy(item.data.data(),&value,sizeof(T));
        return true; // Call pump after queuing, including before a terminal acknowledgment.
    }
    template<class T> bool take(T& value){
        static_assert(std::is_trivially_copyable_v<T>&&!std::is_pointer_v<T>&&sizeof(T)<=256);
        if(!active_||failed()||inbox_.empty())return false;
        auto& item=inbox_.front();if(item.used!=sizeof(T))return fail("control schema");
        std::memcpy(&value,item.data.data(),sizeof(T));inbox_.pop_front();return true;
    }
    bool failed()const{return !fault_.empty();}
    const char* error()const{return fault_.c_str();}
    bool guest()const{return scope_.guest;}
    DWORD peer_pid()const{return pid_;}
    const std::string& nonce()const{return scope_.nonce;}
    const std::string& dll_hash()const{return module_;}
    std::uint32_t sent()const{return sent_;}
    std::uint32_t received()const{return read_;}
    std::uint64_t reliable_bytes()const{return reliable_bytes_;}
    std::uint64_t transient_bytes()const{return motion_bytes_;}
    bool pending()const{return !outbox_.empty();}
};
} // namespace combat_ipc
