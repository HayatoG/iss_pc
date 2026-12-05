// SPDX-License-Identifier: GPL-2.0-or-later
// Actual TlgSettings::Load/Save integration; regression intent from Sraleff PR #574.
#include "tlg_settings.h"
#include "tlg_ini_atomic.h"
#include <cstdlib>
#include <iostream>

static void Check(bool ok) { if (!ok) std::abort(); }
static std::string Read(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary); std::ostringstream s; s << f.rdbuf(); return s.str();
}
static void Config(const std::string& p) {
#ifdef _WIN32
    _putenv_s("TLG_CONFIG", p.c_str());
#else
    setenv("TLG_CONFIG", p.c_str(), 1);
#endif
}
int main(int argc, char** argv) {
    // Cross-language qualification driver can invoke this against its own temporary file.
    if (argc == 3 && std::string(argv[1]) == "--save") {
        Config(argv[2]); TlgSettings::Load(); TlgSettings::Get().vsync = true;
        TlgSettings::Save(); return 0;
    }
    // N3 (Claude): TLG_CONFIG inherited from the parent's Unicode environment (as the launcher passes
    // it), so non-ASCII / non-ANSI profile paths are tested without the narrow argv conversion.
    if (argc == 2 && std::string(argv[1]) == "--save-env") {
        TlgSettings::Load(); TlgSettings::Get().vsync = true; TlgSettings::Save(); return 0;
    }
    // --time-saves N: N real menu saves on the inherited TLG_CONFIG, alternating one value so each
    // one replaces the file; prints the mean and worst wall time of Save() in microseconds.
    if (argc == 3 && std::string(argv[1]) == "--time-saves") {
        TlgSettings::Load();
        const int n = std::atoi(argv[2]);
        double total = 0, worst = 0;
        for (int i = 0; i < n; ++i) {
            TlgSettings::Get().vsync = i % 2;
            const auto t0 = std::chrono::steady_clock::now();
            TlgSettings::Save();
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            total += us; worst = us > worst ? us : worst;
        }
        std::cout << "saves=" << n << " mean_us=" << (n ? total / n : 0) << " worst_us=" << worst << "\n";
        return 0;
    }
    const auto dir = std::filesystem::temp_directory_path() /
        ("iss-ini-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Check(std::filesystem::create_directory(dir));
    const auto p = dir/"tlg.ini";
    const std::string long_binding = "future_action=" + std::string(5000, 'x');
    { std::ofstream f(p); f << "# retain\nrenderer=1\nrenderer=2\nnative_passes=1\nadv_gpu=42\nvsync=0\nbp01=1\nkey_binds=" << long_binding << "\nfuture=" << std::string(20000,'x') << '\n'; }
    Config(p.string()); TlgSettings::Load(); TlgSettings::Get().vsync = true;
    TlgSettings::Get().backport_pref[0] = -1;
    TlgSettings::Save(); const auto once = Read(p);
    Check(once.find("renderer=2\n") != std::string::npos);
    Check(once.find("renderer=1\n") == std::string::npos);
    Check(once.find("native_passes=1\n") != std::string::npos);
    Check(once.find("adv_gpu=42\n") != std::string::npos);
    Check(once.find("vsync=1\n") != std::string::npos);
    Check(once.find("bp01=") == std::string::npos);
    Check(once.find("key_binds="+long_binding+'\n') != std::string::npos);
    Check(once.find("future="+std::string(20000,'x')+'\n') != std::string::npos);
    TlgSettings::Save(); Check(Read(p) == once);
    { auto lock_path=p; lock_path += ".write-lock"; TlgIni::Lock lock(lock_path); Check(lock.held);
      TlgSettings::Get().vsync = false; TlgSettings::Save(); Check(Read(p) == once); }
    const auto unreadable = dir/"directory-not-config";
    std::filesystem::create_directory(unreadable);
    Config(unreadable.string()); TlgSettings::Load(); TlgSettings::Save();
    Check(std::filesystem::is_directory(unreadable)); Check(Read(p) == once);
    Config(p.string()); TlgSettings::Load(); // Successful reload permits saves again.
    Check(TlgIni::Merge(" a =1\na=2\n", "vsync=1\n").find("a=2\n") != std::string::npos);
    std::filesystem::remove_all(dir); // Only the unique test directory created above.
    std::cout << "settings preservation integration passed\n";
}
