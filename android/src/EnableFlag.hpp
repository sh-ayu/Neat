#pragma once
#include <filesystem>
#include <fstream>
#include <string>

namespace neat::android {
inline bool enabledForVersion(std::filesystem::path const& flag) {
    std::error_code error;
    std::filesystem::create_directories(flag.parent_path(), error);
    if (error) return false;
    if (!std::filesystem::exists(flag, error)) {
        if (error) return false;
        std::ofstream output(flag);
        if (!(output << "on\n")) return false;
    }
    std::string value;
    std::ifstream input(flag);
    return (input >> value) && value == "on";
}
}
