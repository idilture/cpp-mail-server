#pragma once

#include <map>
#include <string>
#include <vector>

namespace mail {
bool printMessage(const std::string& raw, const std::string& saveDir);

struct CliArgs {
    std::multimap<std::string, std::string> options;
    std::vector<std::string> positional;
    std::string get(const std::string& key, const std::string& fallback = "") const;
    std::vector<std::string> all(const std::string& key) const;
    bool has(const std::string& key) const { return options.count(key) > 0; }
};

CliArgs parseCliArgs(int argc, char** argv, const std::vector<std::string>& flags = {});

std::string prompt(const std::string& text);
bool readBinaryFile(const std::string& path, std::string& data);
std::string guessContentType(const std::string& filename);
}
