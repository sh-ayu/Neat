#include "EnableFlag.hpp"
#include <chrono>
#include <iostream>
int main() {
    namespace fs = std::filesystem;
    using neat::android::enabledForVersion;
    auto dir = fs::temp_directory_path() / ("Neat-flag-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) return 1;
    auto flag = dir / "config" / "enable-1.26.71.1.txt";
    if (!enabledForVersion(flag) || !fs::exists(flag)) return 2;
    for (std::string setting : {"off", "", "bad", "on"}) {
        std::ofstream(flag) << setting;
        if (enabledForVersion(flag) != (setting == "on")) return 3;
        std::string saved;
        std::getline(std::ifstream(flag), saved);
        if (saved != setting) return 4;
    }
    if (enabledForVersion(flag / "invalid")) return 5;
    fs::remove(flag);
    fs::remove(flag.parent_path());
    fs::remove(dir);
    std::cout << "Fresh install, upgrade, invalid and inaccessible settings passed\n";
}
