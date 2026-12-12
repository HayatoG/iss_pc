// SPDX-License-Identifier: GPL-2.0-or-later
// Native fixture, prepared only. Run in a disposable CTest working directory.
#include "tlg_settings.h"
#include "smoke_dash_preference.h"
#include <cassert>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <cstdlib>
extern "C" int tlggpu_smoke_dash_preference(void);
static std::string read(const char* p){std::ifstream f(p);std::ostringstream s;s<<f.rdbuf();return s.str();}
int main(){
    assert(!SmokePreference::Parse(""));assert(!SmokePreference::Parse("true"));
    assert(!SmokePreference::Parse("1junk"));assert(!SmokePreference::Parse("-1"));
    assert(SmokePreference::Parse(" 1 \t"));assert(!SmokePreference::Parse("0"));
    assert(tlggpu_smoke_dash_preference()==-1);
    const char* path="smoke-preferences-fixture.ini";
    assert(!std::filesystem::exists(path));
#ifdef _WIN32
    _putenv_s("TLG_CONFIG",path);
#else
    setenv("TLG_CONFIG",path,1);
#endif
    {std::ofstream f(path);f<<"# preserve fixture\nunknown_future_key=42\niss_power_switch_enabled=0\niss_unlimited_smoke_dash=1junk\n";}
    TlgSettings::Load();assert(tlggpu_smoke_dash_preference()==0);
    assert(TlgSettings::SaveUnlimitedSmokeDash(true));
    assert(tlggpu_smoke_dash_preference()==1);
    auto text=read(path);assert(text.find("unknown_future_key=42")!=std::string::npos);
    assert(text.find("iss_power_switch_enabled=0")!=std::string::npos);
    TlgSettings::Save();text=read(path);assert(text.find("unknown_future_key=42")!=std::string::npos);
    assert(text.find("# preserve fixture")!=std::string::npos);
    TlgSettings::Load();assert(tlggpu_smoke_dash_preference()==1);
    assert(TlgSettings::SaveUnlimitedSmokeDash(false));
    TlgSettings::Load();assert(tlggpu_smoke_dash_preference()==0);
    std::filesystem::remove(path);
    return 0;
}
