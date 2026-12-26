#pragma once
#include <string>
namespace bd {
std::string sha256Hex(const std::string& data);
std::string sha256File(const std::string& path, bool* ok = nullptr);
std::string base64Encode(const std::string& data);
std::string base64Decode(const std::string& data);
}
