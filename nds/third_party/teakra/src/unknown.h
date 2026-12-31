#pragma once
#include <cstdio>

// (Trinuki: what is not known yet is said a few times, not each time)
template <typename... Args>
void Unknown(const char* format, Args... args) {
    static int said = 0;
    if (said++ < 4) {
        std::fprintf(stderr, "dsp: ");
        if constexpr (sizeof...(args) == 0)
            std::fputs(format, stderr);
        else
            std::fprintf(stderr, format, args...);
        std::fputs("\n", stderr);
    }
}
