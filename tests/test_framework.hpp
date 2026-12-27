#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace nshb::test {

struct TestFailure : public std::exception {
    std::string msg;
    explicit TestFailure(std::string m) : msg(std::move(m)) {}
    const char* what() const noexcept override { return msg.c_str(); }
};

struct TestSuite {
    std::string suite_name;
    int passed = 0;
    int failed = 0;

    explicit TestSuite(std::string name) : suite_name(std::move(name)) {}

    void run(const std::string& name, const std::function<void()>& fn) {
        try {
            fn();
            ++passed;
            std::printf("[PASS] %s :: %s\n", suite_name.c_str(), name.c_str());
        } catch (const TestFailure& f) {
            ++failed;
            std::fprintf(stderr, "[FAIL] %s :: %s\n       %s\n",
                         suite_name.c_str(), name.c_str(), f.msg.c_str());
        } catch (const std::exception& e) {
            ++failed;
            std::fprintf(stderr, "[FAIL] %s :: %s (exception: %s)\n",
                         suite_name.c_str(), name.c_str(), e.what());
        }
    }

    int exit_code() const {
        std::printf("Suite %s: %d passed, %d failed\n", suite_name.c_str(), passed, failed);
        return failed == 0 ? 0 : 1;
    }
};

#define NSHB_EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            std::ostringstream _oss; \
            _oss << __FILE__ << ":" << __LINE__ << " expected true: " << #cond; \
            throw nshb::test::TestFailure(_oss.str()); \
        } \
    } while (0)

#define NSHB_EXPECT_FALSE(cond) \
    do { \
        if ((cond)) { \
            std::ostringstream _oss; \
            _oss << __FILE__ << ":" << __LINE__ << " expected false: " << #cond; \
            throw nshb::test::TestFailure(_oss.str()); \
        } \
    } while (0)

#define NSHB_EXPECT_EQ(a, b) \
    do { \
        auto _va = (a); \
        auto _vb = (b); \
        if (!(_va == _vb)) { \
            std::ostringstream _oss; \
            _oss << __FILE__ << ":" << __LINE__ << " expected " << #a << " == " << #b; \
            throw nshb::test::TestFailure(_oss.str()); \
        } \
    } while (0)

#define NSHB_EXPECT_NE(a, b) \
    do { \
        auto _va = (a); \
        auto _vb = (b); \
        if (_va == _vb) { \
            std::ostringstream _oss; \
            _oss << __FILE__ << ":" << __LINE__ << " expected " << #a << " != " << #b; \
            throw nshb::test::TestFailure(_oss.str()); \
        } \
    } while (0)

} // namespace nshb::test
