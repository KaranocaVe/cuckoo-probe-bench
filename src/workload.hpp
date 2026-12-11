#pragma once

#include "table.hpp"

#include <algorithm>
#include <string_view>

namespace cuckoo {

enum class Distribution { uniform, hotspot, bucket_local };

inline std::string_view name(Distribution distribution) {
    switch (distribution) {
    case Distribution::uniform:
        return "uniform";
    case Distribution::hotspot:
        return "hotspot";
    case Distribution::bucket_local:
        return "bucket-local";
    }
    throw std::invalid_argument("invalid distribution");
}

// Rejection sampling gives the same bounded draws across standard libraries.
inline uint64_t sample(std::mt19937_64& rng, uint64_t bound) {
    const uint64_t threshold = (uint64_t{0} - bound) % bound;
    uint64_t draw;
    do {
        draw = rng();
    } while (draw < threshold);
    return draw % bound;
}

template <class T> void shuffle(std::vector<T>& items, std::mt19937_64& rng) {
    for (size_t count = items.size(); count > 1; --count) {
        std::swap(items[count - 1], items[sample(rng, count)]);
    }
}

struct Queries {
    std::vector<Key> keys;
    uint64_t expected_sum = 0;
};

inline Queries make_queries(const Table& table, unsigned hit_pct, size_t count,
                            Distribution distribution, std::mt19937_64& rng) {
    Queries queries;
    queries.keys.reserve(count);
    const size_t hit_count = count * hit_pct / 100;
    const uint32_t hot_count = std::max(uint32_t{1}, table.size / 100);
    for (size_t i = 0; i < hit_count; ++i) {
        const bool hot = distribution == Distribution::hotspot && sample(rng, 100) < 90;
        const auto id = static_cast<uint32_t>(1 + sample(rng, hot ? hot_count : table.size));
        queries.keys.push_back(key_for(id));
        queries.expected_sum += table.next(id);
    }
    for (size_t i = hit_count; i < count; ++i) {
        const auto id =
            static_cast<uint32_t>(table.size + 1 + sample(rng, UINT32_MAX - table.size));
        queries.keys.push_back(key_for(id));
    }
    shuffle(queries.keys, rng);
    if (distribution == Distribution::bucket_local) {
        std::stable_sort(queries.keys.begin(), queries.keys.end(), [&table](Key lhs, Key rhs) {
            return table.index1(lhs) < table.index1(rhs);
        });
    }
    return queries;
}

} // namespace cuckoo
