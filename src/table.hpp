#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>

namespace cuckoo {
constexpr unsigned slots = 4;
constexpr size_t MiB = size_t{1} << 20;
using Key = uint32_t;
using Value = uint32_t;

struct alignas(32) Bucket {
    Key keys[slots]{};
    Value values[slots]{};
};
static_assert(sizeof(Bucket) == 32);

// A permutation of 32-bit integers. Zero is reserved for empty slots.
inline Key key_for(uint32_t id) {
    id = (id ^ (id >> 16)) * 0x7feb352dU;
    id = (id ^ (id >> 15)) * 0x846ca68bU;
    return id ^ (id >> 16);
}

struct Table {
    std::vector<Bucket> buckets;
    size_t half;
    unsigned shift;
    uint64_t salt;
    uint32_t size;

    Table(size_t bytes, uint64_t salt, unsigned load)
        : buckets(bucket_count(bytes, load)), half(buckets.size() / 2),
          shift(64u - std::countr_zero(half)), salt(salt),
          size(static_cast<uint32_t>(buckets.size() * slots * load / 100)) {}

    static size_t bucket_count(size_t bytes, unsigned load) {
        if (bytes < 1024 || bytes > 512 * MiB || !std::has_single_bit(bytes) || load == 0 ||
            load > 95) {
            throw std::invalid_argument("table requires a power of two from 1 KiB to 512 MiB "
                                        "and a load percentage from 1 to 95");
        }
        return bytes / sizeof(Bucket);
    }

    size_t index1(Key key) const { return ((key ^ salt) * 0x9e3779b97f4a7c15ULL) >> shift; }

    size_t index2(Key key) const {
        return half + (((key ^ salt) * 0xd6e8feb86659fd93ULL) >> shift);
    }

    static unsigned filled(const Bucket& bucket) {
        return unsigned(bucket.keys[0] != 0) + unsigned(bucket.keys[1] != 0) +
               unsigned(bucket.keys[2] != 0) + unsigned(bucket.keys[3] != 0);
    }

    Value next(uint32_t id) const { return key_for(id == size ? 1 : id + 1); }

    bool fill(std::mt19937_64& rng) {
        for (uint32_t id = 1; id <= size; ++id) {
            auto key = key_for(id);
            auto value = next(id);
            const auto first = index1(key);
            const auto second = index2(key);
            const auto first_used = filled(buckets[first]);
            const auto second_used = filled(buckets[second]);
            size_t index = first_used <= second_used ? first : second;
            for (unsigned kick = 0;; ++kick) {
                if (kick == 512)
                    return false;
                auto& bucket = buckets[index];
                const unsigned used = filled(bucket);
                if (used < slots) {
                    bucket.keys[used] = key;
                    bucket.values[used] = value;
                    break;
                }
                const unsigned slot = rng() & (slots - 1);
                std::swap(bucket.keys[slot], key);
                std::swap(bucket.values[slot], value);
                index = index < half ? index2(key) : index1(key);
            }
        }
        return true;
    }

    double primary_share() const {
        const auto primary =
            std::accumulate(buckets.begin(), buckets.begin() + half, size_t{0},
                            [](size_t sum, const Bucket& bucket) { return sum + filled(bucket); });
        return static_cast<double>(primary) / size;
    }
};

// Failed attempts are discarded because a kick limit can leave an unplaced key.
inline Table build_table(size_t bytes, unsigned load, std::mt19937_64& rng) {
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        Table table(bytes, rng(), load);
        if (table.fill(rng))
            return table;
    }
    throw std::runtime_error("insertion exhausted eight salts at the requested load");
}

} // namespace cuckoo
