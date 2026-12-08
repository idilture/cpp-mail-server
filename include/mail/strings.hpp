#pragma once

#include <string>
#include <vector>

namespace mail {
std::string toLower(std::string s);
std::string toUpper(std::string s);
std::string trim(const std::string& s);
std::vector<std::string> split(const std::string& s, char sep);
std::string join(const std::vector<std::string>& parts, const std::string& sep);
bool startsWithNoCase(const std::string& s, const std::string& prefix);
bool equalsNoCase(const std::string& a, const std::string& b);

bool isValidUsername(const std::string& name);

bool isValidAddress(const std::string& address);

std::string extractAddress(const std::string& text);
std::string localPart(const std::string& address);
std::string domainPart(const std::string& address);

std::string sanitizeFilename(const std::string& name);

std::string normalizeLineEndings(const std::string& text);

std::string formatDouble(double value, int precision = 2);
std::string currentDateRfc();
long long nowMillis();

unsigned long long fnv1a64(const std::string& data);
std::string toHex(unsigned long long value);
}
