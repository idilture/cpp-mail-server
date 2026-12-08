#include "mail/strings.hpp"
#include "test_support.hpp"

using namespace mail;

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
