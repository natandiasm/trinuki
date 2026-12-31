#pragma once

#include <algorithm>
#include <functional>
#include <limits>
#include <vector>
#include "common_types.h"

namespace Teakra {

class CoreTiming {
public:
    class Callbacks {
    public:
        virtual ~Callbacks() = default;
        virtual void Tick() = 0;
        virtual u64 GetMaxSkip() const = 0;
        virtual void Skip(u64) = 0;
        static constexpr u64 Infinity = std::numeric_limits<u64>::max();
    };

    // (Trinuki: nothing is told of a tick that changes nothing. How many went by is told when one does, or when a register
    // is looked at)
    void Tick() {
        if (quiet) {
            --quiet;
            ++owed;
            return;
        }
        Settle();
        for (const auto& callbacks : registered_callbacks) {
            callbacks->Tick();
        }
        quiet = Callbacks::Infinity;
        for (const auto& callbacks : registered_callbacks) {
            quiet = std::min(quiet, callbacks->GetMaxSkip());
        }
    }

    void Settle() {
        if (owed) {
            for (const auto& callbacks : registered_callbacks) {
                callbacks->Skip(owed);
            }
        }
        owed = quiet = 0;
    }

    u64 Skip(u64 maximum) {
        Settle();
        u64 ticks = maximum;
        for (const auto& callbacks : registered_callbacks) {
            ticks = std::min(ticks, callbacks->GetMaxSkip());
        }
        for (const auto& callbacks : registered_callbacks) {
            callbacks->Skip(ticks);
        }
        return ticks;
    }

    void RegisterCallbacks(Callbacks* callbacks) {
        registered_callbacks.push_back(std::move(callbacks));
    }

private:
    u64 quiet = 0, owed = 0;
    std::vector<Callbacks*> registered_callbacks;
};
} // namespace Teakra
