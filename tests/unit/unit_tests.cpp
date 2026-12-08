#include "mail/base64.hpp"
#include "mail/strings.hpp"
#include "test_support.hpp"

using namespace mail;

namespace {
std::string allBytes() {
    std::string s;
    for (int i = 0; i < 256; ++i) s += static_cast<char>(i);
    return s;
}

std::string deterministicBytes(size_t n, unsigned seed) {
    std::string s(n, '\0');
    unsigned x = seed;
    for (size_t i = 0; i < n; ++i) {
        x = x * 1103515245u + 12345u;
        s[i] = static_cast<char>((x >> 16) & 0xFF);
    }
    return s;
}

}

TEST(base64_rfc4648_vectors) {
    CHECK_EQ(encodeBase64(""), std::string(""));
    CHECK_EQ(encodeBase64("f"), std::string("Zg=="));
    CHECK_EQ(encodeBase64("fo"), std::string("Zm8="));
    CHECK_EQ(encodeBase64("foo"), std::string("Zm9v"));
    CHECK_EQ(encodeBase64("foob"), std::string("Zm9vYg=="));
    CHECK_EQ(encodeBase64("fooba"), std::string("Zm9vYmE="));
    CHECK_EQ(encodeBase64("foobar"), std::string("Zm9vYmFy"));
}

TEST(base64_round_trip_binary_all_lengths) {
    for (size_t n = 0; n <= 300; ++n) {
        std::string data = deterministicBytes(n, static_cast<unsigned>(n) + 7);
        std::string decoded;
        CHECK(decodeBase64(encodeBase64(data), decoded));
        CHECK(decoded == data);
        CHECK(decodeBase64(encodeBase64Lines(data, 76), decoded));
        CHECK(decoded == data);
    }
    std::string decoded;
    CHECK(decodeBase64(encodeBase64(allBytes()), decoded));
    CHECK(decoded == allBytes());
}

TEST(base64_rejects_invalid_input) {
    std::string out;
    CHECK(!decodeBase64("Zg=", out));
    CHECK(!decodeBase64("Zg==Zg==", out));
    CHECK(!decodeBase64("Z===", out));
    CHECK(!decodeBase64("Zm9v!A==", out));
    CHECK(!decodeBase64("Zm=v", out));
    CHECK(decodeBase64(" Zm9v\r\nYmFy ", out));
    CHECK_EQ(out, std::string("foobar"));
}

TEST(base64_expansion_is_about_one_third) {
    std::string data(300000, 'x');
    double ratio = static_cast<double>(encodeBase64(data).size()) / data.size();
    CHECK(ratio > 1.33 && ratio < 1.34);
}

TEST(usernames_addresses_and_filenames_are_sanitised) {
    CHECK(isValidUsername("test"));
    CHECK(!isValidUsername("../test1"));
    CHECK(!isValidUsername("Test1"));
    CHECK(!isValidUsername(""));
    CHECK(isValidAddress("test@mail.local"));
    CHECK(!isValidAddress("test@@mail.local"));
    CHECK(!isValidAddress("test@mail..local"));
    CHECK(!isValidAddress("a b@mail.local"));
    CHECK_EQ(sanitizeFilename("../../etc/passwd"), std::string("passwd"));
    CHECK_EQ(sanitizeFilename("C:\\temp\\report final.pdf"), std::string("report_final.pdf"));
    CHECK_EQ(sanitizeFilename(".."), std::string("attachment.bin"));
}

int main(int argc, char** argv) { return testing::runAll(argc, argv); }
