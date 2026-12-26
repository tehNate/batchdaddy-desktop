#include "core/crypto.h"
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <fstream>
#include <vector>
#include <cstdio>
namespace bd {
static std::string hex(const unsigned char* data, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string out; out.resize(n * 2);
    for (size_t i = 0; i < n; ++i) { out[2*i] = d[data[i] >> 4]; out[2*i+1] = d[data[i] & 0xf]; }
    return out;
}
std::string sha256Hex(const std::string& data) {
    unsigned char md[EVP_MAX_MD_SIZE]; unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    EVP_DigestUpdate(ctx, data.data(), data.size());
    EVP_DigestFinal_ex(ctx, md, &len);
    EVP_MD_CTX_free(ctx);
    return hex(md, len);
}
std::string sha256File(const std::string& path, bool* ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { if (ok) *ok = false; return ""; }
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    std::vector<char> buf(1024 * 1024);
    while (in) {
        in.read(buf.data(), (std::streamsize)buf.size());
        std::streamsize n = in.gcount();
        if (n > 0) EVP_DigestUpdate(ctx, buf.data(), (size_t)n);
    }
    unsigned char md[EVP_MAX_MD_SIZE]; unsigned int len = 0;
    EVP_DigestFinal_ex(ctx, md, &len);
    EVP_MD_CTX_free(ctx);
    if (ok) *ok = true;
    return hex(md, len);
}
std::string base64Encode(const std::string& data) {
    if (data.empty()) return "";
    std::string out(((data.size() + 2) / 3) * 4 + 1, '\0');
    int n = EVP_EncodeBlock((unsigned char*)out.data(), (const unsigned char*)data.data(), (int)data.size());
    out.resize(n > 0 ? n : 0);
    return out;
}
std::string base64Decode(const std::string& data) {
    if (data.empty()) return "";
    std::vector<unsigned char> out((data.size() * 3) / 4 + 4);
    int n = EVP_DecodeBlock(out.data(), (const unsigned char*)data.data(), (int)data.size());
    if (n < 0) return "";
    size_t pad = 0;
    if (!data.empty() && data.back() == '=') pad++;
    if (data.size() > 1 && data[data.size()-2] == '=') pad++;
    n -= (int)pad;
    return std::string((char*)out.data(), (size_t)std::max(0, n));
}
}
