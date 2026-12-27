// Minimal stand-in for aurora's logging.hpp (fmt-style Module), used by the copied OSAlloc.cpp.
// Aurora (MIT) is the origin of OSAlloc.cpp; see the header of that file.
#pragma once
#include <cstdio>
#include <cstdlib>
namespace aurora {
struct Module {
    const char* name;
    explicit constexpr Module(const char* n) noexcept : name(n) {}
    template <typename... T> void debug(const char*, T&&...) const noexcept {}
    template <typename... T> void info(const char* f, T&&...) const noexcept { std::fprintf(stderr, "[%s] %s\n", name, f); }
    template <typename... T> void warn(const char* f, T&&...) const noexcept { std::fprintf(stderr, "[%s] WARN %s\n", name, f); }
    template <typename... T> void error(const char* f, T&&...) const noexcept { std::fprintf(stderr, "[%s] ERROR %s\n", name, f); }
    template <typename... T> [[noreturn]] void fatal(const char* f, T&&...) const noexcept {
        std::fprintf(stderr, "[%s] FATAL %s\n", name, f);
        std::abort();
    }
};
} // namespace aurora
