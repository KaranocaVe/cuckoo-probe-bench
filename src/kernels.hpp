#pragma once

#include "table.hpp"

#include <span>

namespace cuckoo {

struct Variant {
    const char* name;
    uint64_t (*batch_run)(const Table&, const Key*, size_t, size_t, size_t);
    Key (*dep_run)(const Table&, Key, size_t, size_t);
    bool prefetch = false;
    bool control = false;
};

std::span<const Variant> variants();
size_t opaque_zero();

} // namespace cuckoo
