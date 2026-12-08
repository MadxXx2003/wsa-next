#pragma once
#include <atomic>
#include <cstdlib>
#include <cstring>
namespace WN::Nfc::HostLog {
enum class Level : int { Quiet=0, Normal=1, Verbose=2, Debug=3 };
inline std::atomic<int>& Storage() {
    static std::atomic<int> value{1};
    return value;
}
inline Level Parse(const char* s) noexcept {
    if (!s) return Level::Normal;
    if (_stricmp(s,"quiet")==0 || std::strcmp(s,"0")==0) return Level::Quiet;
    if (_stricmp(s,"normal")==0 || std::strcmp(s,"1")==0) return Level::Normal;
    if (_stricmp(s,"verbose")==0 || std::strcmp(s,"2")==0) return Level::Verbose;
    if (_stricmp(s,"debug")==0 || std::strcmp(s,"3")==0) return Level::Debug;
    return Level::Normal;
}
inline void Initialize(int argc,char** argv) {
    if (const char* env=std::getenv("WSA_NFC_LOG_LEVEL")) Storage().store((int)Parse(env));
    for(int i=1;i<argc;++i) {
        if(std::strncmp(argv[i],"--log-level=",12)==0) Storage().store((int)Parse(argv[i]+12));
        else if(std::strcmp(argv[i],"--log-level")==0 && i+1<argc) Storage().store((int)Parse(argv[++i]));
    }
}
inline bool Enabled(Level level) noexcept { return Storage().load() >= (int)level; }
inline const char* Name() noexcept {
    switch((Level)Storage().load()) {
    case Level::Quiet:return "quiet";
    case Level::Verbose:return "verbose";
    case Level::Debug:return "debug";
    default:return "normal";
    }
}
}
