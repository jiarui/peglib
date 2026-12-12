// Shared doctest implementation entry point.
// Provides main() for every test executable. Do NOT define
// DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN in any other TU.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#if defined(_MSC_VER) && defined(_DEBUG)

#include <cstdio>
#include <cstdlib>

#include <crtdbg.h>

// Where a report of MSVC's debug CRT goes. By default a failed assert opens
// a message box and waits for a click. In a test run nobody clicks: a Debug
// build that hits one says nothing and stops until ctest's timeout runs out.
// Every report is written to stderr here instead. A warning goes on: a leak
// report at exit does not end the run. An error or a failed assert ends the
// run: doctest reports the case as crashed and the test program fails. After
// a failed assert what it checked no longer holds, and nothing that follows
// can be trusted.
extern "C" __declspec(dllimport) unsigned int __stdcall SetErrorMode(unsigned int mode_);

namespace
{
int __cdecl debug_crt_report(int kind, wchar_t* message, int* answer)
{
    // Narrow and ASCII whatever the message holds: stderr is not asked to
    // convert.
    for (; *message != L'\0'; ++message) {
        const auto c = static_cast<unsigned int>(*message);
        std::fputc(c < 128 ? static_cast<int>(c) : '?', stderr);
    }
    std::fflush(stderr);
    if (kind == _CRT_WARN) {
        *answer = 0; // reported; the run goes on
        return TRUE;
    }
    std::abort();
}

// Windows shows no box of its own for the way the run ends.
const int debug_crt_reports_ = [] {
    SetErrorMode(0x0001 | 0x0002 | 0x8000);
    return _CrtSetReportHookW2(_CRT_RPTHOOK_INSTALL, &debug_crt_report);
}();
} // namespace

#endif
