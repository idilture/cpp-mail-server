#pragma once

#include <string>

namespace mail {
std::string encodeBase64(const std::string& data);

std::string encodeBase64Lines(const std::string& data, size_t lineLength = 76);

bool decodeBase64(const std::string& text, std::string& out);
}
