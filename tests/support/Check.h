#pragma once
#include <Windows.h>

#include <chrono>
#include <cstdio>
#include <future>
#include <initializer_list>
#include <string>
#include <thread>

// The no-framework checks LayerTests.cpp uses, shared by the pipe-backed test
// exes: each check prints what it compared, and RunTests returns the failure
// count. These tests do real pipe I/O, so RunTests also puts a deadline on
// every test: one that hangs is reported by name and ends the process, instead
// of blocking ctest.
namespace test
{

constexpr DWORD kWaitMs    = 5000;    // bound on one wait; only a broken build reaches it
constexpr auto  kTestLimit = std::chrono::seconds(20);

inline int failures = 0;

inline void CheckEq(const char *what, long long got, long long want)
{
    const bool isOk = got == want;
    std::printf("%s  %-60s got %lld, want %lld\n", isOk ? "PASS" : "FAIL", what, got, want);
    if (!isOk)
    {
        ++failures;
    }
}

inline void CheckStr(const char *what, const std::string &got, const std::string &want)
{
    const bool isOk = got == want;
    std::printf("%s  %-60s got \"%s\", want \"%s\"\n", isOk ? "PASS" : "FAIL", what,
                got.c_str(), want.c_str());
    if (!isOk)
    {
        ++failures;
    }
}

inline void CheckTrue(const char *what, bool got)
{
    CheckEq(what, got ? 1 : 0, 1);
}

// Polls until pred() holds. False if it still does not after kWaitMs.
template <typename Pred>
bool WaitFor(Pred pred)
{
    const ULONGLONG deadline = GetTickCount64() + kWaitMs;
    while (!pred())
    {
        if (GetTickCount64() >= deadline)
        {
            return false;
        }
        Sleep(1);
    }
    return true;
}

struct TestCase
{
    const char *name;
    void      (*run)();
};

inline void RunOne(const TestCase &test)
{
    std::printf("-- %s\n", test.name);
    std::promise<void> done;
    std::jthread       watchdog([&test, isDone = done.get_future()]
    {
        if (isDone.wait_for(kTestLimit) != std::future_status::ready)
        {
            std::printf("FAIL  %s: still running at the deadline\n", test.name);
            std::fflush(stdout);
            TerminateProcess(GetCurrentProcess(), 1);
        }
    });
    test.run();
    done.set_value();
}

inline int RunTests(std::initializer_list<TestCase> tests)
{
    for (const TestCase &test : tests)
    {
        RunOne(test);
    }
    std::printf("\n%d failure(s)\n", failures);
    return failures;
}

}
