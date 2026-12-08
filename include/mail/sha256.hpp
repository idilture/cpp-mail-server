#pragma once

#include <string>

namespace mail {
std::string sha256Hex(const std::string& data);
std::string randomSalt();
std::string hashPassword(const std::string& salt, const std::string& password);
bool sameText(const std::string& a, const std::string& b);
}
