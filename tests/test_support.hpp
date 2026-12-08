#pragma once

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

namespace testing {
struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

inline void fail(const char* file, int line, const std::string& what) {
    std::ostringstream os;
    os << file << ":" << line << ": " << what;
    throw Failure(os.str());
}

inline int runAll(int argc, char** argv) {
    std::string filter = argc > 1 ? argv[1] : "";
    int passed = 0, failed = 0;
    for (const TestCase& t : registry()) {
        if (!filter.empty() && std::string(t.name).find(filter) == std::string::npos) continue;
        auto start = std::chrono::steady_clock::now();
        std::cout << "[ RUN      ] " << t.name << std::endl;
        try {
            t.fn();
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            std::cout << "[       OK ] " << t.name << " (" << ms << " ms)" << std::endl;
            ++passed;
        } catch (const std::exception& ex) {
            std::cout << "[  FAILED  ] " << t.name << "\n    " << ex.what() << std::endl;
            ++failed;
        }
    }
    std::cout << "\n" << passed << " passed, " << failed << " failed" << std::endl;
    return failed == 0 ? 0 : 1;
}

class TempDir {
public:
    TempDir() {
        static std::atomic<int> counter{0};
        std::random_device rd;
        path_ = std::filesystem::temp_directory_path() /
                ("mailsys-test-" + std::to_string(::getpid()) + "-" + std::to_string(++counter) + "-" +
                 std::to_string(rd() % 100000));
        std::filesystem::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

}

#define TEST(name) \
    static void name(); \
    static ::testing::Registrar registrar_##name(#name, name); \
    static void name()

#define CHECK(cond) \
    do { \
        if (!(cond)) ::testing::fail(__FILE__, __LINE__, "CHECK(" #cond ") failed"); \
    } while (0)

#define CHECK_EQ(a, b) \
    do { \
        auto va_ = (a); \
        auto vb_ = (b); \
        if (!(va_ == vb_)) { \
            std::ostringstream os_; \
            os_ << "CHECK_EQ(" #a ", " #b ") failed: [" << va_ << "] vs [" << vb_ << "]"; \
            ::testing::fail(__FILE__, __LINE__, os_.str()); \
        } \
    } while (0)

#define CHECK_CONTAINS(haystack, needle) \
    do { \
        std::string h_ = (haystack); \
        std::string n_ = (needle); \
        if (h_.find(n_) == std::string::npos) \
            ::testing::fail(__FILE__, __LINE__, "expected [" + h_.substr(0, 300) + "] to contain [" + n_ + "]"); \
    } while (0)
