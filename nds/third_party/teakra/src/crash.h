#pragma once
#include <stdexcept>
#include <string>

// (Trinuki: what goes wrong stops this processor, not the app)
[[noreturn]] inline void Assert(const char* expression, const char* file, int line) {
    throw std::runtime_error(std::string(expression) + ", " + file + ":" + std::to_string(line));
}

#define ASSERT(EXPRESSION) ((EXPRESSION) ? (void)0 : Assert(#EXPRESSION, __FILE__, __LINE__))
#define UNREACHABLE() Assert("UNREACHABLE", __FILE__, __LINE__)
