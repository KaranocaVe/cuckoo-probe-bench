#include <arm_neon.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <barrier>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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
static Key key_for(uint32_t id) {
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

    Table(size_t bytes, uint64_t salt)
        : buckets(bytes / sizeof(Bucket)), half(buckets.size() / 2),
          shift(64u - std::countr_zero(half)), salt(salt),
          size(static_cast<uint32_t>(buckets.size() * slots * 85 / 100)) {}

    size_t index1(Key key) const {
        return ((key ^ salt) * 0x9e3779b97f4a7c15ULL) >> shift;
    }

    size_t index2(Key key) const {
        return half + (((key ^ salt) * 0xd6e8feb86659fd93ULL) >> shift);
    }

    static unsigned filled(const Bucket& bucket) {
        return unsigned(bucket.keys[0] != 0) + unsigned(bucket.keys[1] != 0) +
               unsigned(bucket.keys[2] != 0) + unsigned(bucket.keys[3] != 0);
    }

    Value next(uint32_t id) const { return key_for(id == size ? 1 : id + 1); }

    void fill(std::mt19937_64& rng) {
        for (uint32_t id = 1; id <= size; ++id) {
            auto key = key_for(id);
            auto value = next(id);
            const auto first = index1(key);
            const auto second = index2(key);
            const auto first_used = filled(buckets[first]);
            const auto second_used = filled(buckets[second]);
            size_t index = first_used <= second_used ? first : second;
            for (unsigned kick = 0;; ++kick) {
                if (kick == 512) throw std::runtime_error("cuckoo insertion exhausted its kicks");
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
    }

    double primary_share() const {
        const auto primary = std::accumulate(buckets.begin(), buckets.begin() + half, size_t{0},
            [](size_t sum, const Bucket& bucket) { return sum + filled(bucket); });
        return static_cast<double>(primary) / size;
    }
};

enum class Kernel { branch, scalar_loop, scalar_unroll, scalar_index, neon, neon_index,
                    parallel2, serial2, scalar_swar };

static Value branch_lookup(const Table& table, Key key) {
    const auto& first = table.buckets[table.index1(key)];
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < slots; ++i) {
        if (first.keys[i] == key) return first.values[i];
    }
    const auto& second = table.buckets[table.index2(key)];
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < slots; ++i) {
        if (second.keys[i] == key) return second.values[i];
    }
    return 0;
}

static Value scalar_loop(const Bucket& first, const Bucket& second, Key key) {
    Value result = 0;
#pragma clang loop unroll(disable)
    for (unsigned i = 0; i < slots; ++i) {
        result |= first.values[i] & (0u - uint32_t(first.keys[i] == key));
        result |= second.values[i] & (0u - uint32_t(second.keys[i] == key));
    }
    return result;
}

static Value scalar_unroll(const Bucket& first, const Bucket& second, Key key) {
    Value result = 0;
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < slots; ++i) {
        result |= first.values[i] & (0u - uint32_t(first.keys[i] == key));
        result |= second.values[i] & (0u - uint32_t(second.keys[i] == key));
    }
    return result;
}

static uint32_t scalar_mask(const Bucket& bucket, Key key) {
    uint32_t mask = 0;
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < slots; ++i) mask |= uint32_t(bucket.keys[i] == key) << i;
    return mask;
}

static uint64_t neon_mask(const Bucket& bucket, uint32x4_t target) {
    const auto equal = vceqq_u32(vld1q_u32(bucket.keys), target);
    return vget_lane_u64(vreinterpret_u64_u16(vshrn_n_u32(equal, 16)), 0);
}

static uint64_t swar_mask(const Bucket& bucket, uint64_t target) {
    uint64_t low, high;
    std::memcpy(&low, bucket.keys, sizeof(low));
    std::memcpy(&high, bucket.keys + 2, sizeof(high));
    const auto mark_zero = [](uint64_t word) {
        // Borrow can also flag the upper lane, but only when the lower lane
        // matches. Taking the earliest flag within either pair stays exact.
        return (word - 0x0000000100000001ULL) & ~word & 0x8000000080000000ULL;
    };
    // A match marks bit 15, 47, 31 or 63 in slots 0, 1, 2 or 3 respectively.
    return (mark_zero(low ^ target) >> 16) | mark_zero(high ^ target);
}

template <unsigned lane_shift, bool swap_lane_bits = false, class Mask>
static Value select_value(const Bucket& first, const Bucket& second, Mask m1, Mask m2) {
    // Keys occur once. On a miss, load any in-bounds slot and mask its value to zero.
    const Mask match = m1 | m2;
    unsigned slot = (std::countr_zero(match) >> lane_shift) & (slots - 1);
    if constexpr (swap_lane_bits) slot = ((slot & 1u) << 1) | (slot >> 1);
    const auto& bucket = m1 != 0 ? first : second;
    return bucket.values[slot] & (0u - uint32_t(match != 0));
}

static Value neon_lookup(const Bucket& first, const Bucket& second, Key key) {
    const auto target = vdupq_n_u32(key);
    const auto value1 = vandq_u32(vceqq_u32(vld1q_u32(first.keys), target),
                                   vld1q_u32(first.values));
    const auto value2 = vandq_u32(vceqq_u32(vld1q_u32(second.keys), target),
                                   vld1q_u32(second.values));
    return vaddvq_u32(vorrq_u32(value1, value2));
}

static size_t controlled_index(size_t index, Key dependency, size_t zero) {
    // The harness passes zero at run time. Both controls execute the same two
    // ALU operations and access the same addresses. Only the ready time of
    // dependency (the query key or a loaded key from bucket 1) changes.
    size_t result;
    asm("and %w[out], %w[dep], %w[zero]\n\tadd %[out], %[out], %[index]"
        : [out] "=&r"(result)
        : [dep] "r"(dependency), [zero] "r"(zero), [index] "r"(index));
    return result;
}

template <Kernel kernel>
static Value lookup(const Table& table, Key key, size_t zero) {
    if constexpr (kernel == Kernel::branch) {
        return branch_lookup(table, key);
    } else {
        const auto& first = table.buckets[table.index1(key)];
        size_t second_index = table.index2(key);
        if constexpr (kernel == Kernel::parallel2) {
            second_index = controlled_index(second_index, key, zero);
        } else if constexpr (kernel == Kernel::serial2) {
            second_index = controlled_index(second_index, first.keys[0], zero);
        }
        const auto& second = table.buckets[second_index];
        if constexpr (kernel == Kernel::scalar_loop) {
            return scalar_loop(first, second, key);
        } else if constexpr (kernel == Kernel::neon) {
            return neon_lookup(first, second, key);
        } else if constexpr (kernel == Kernel::scalar_index) {
            return select_value<0>(first, second, scalar_mask(first, key), scalar_mask(second, key));
        } else if constexpr (kernel == Kernel::neon_index) {
            const auto target = vdupq_n_u32(key);
            return select_value<4>(first, second, neon_mask(first, target), neon_mask(second, target));
        } else if constexpr (kernel == Kernel::scalar_swar) {
            const uint64_t target = uint64_t(key) | (uint64_t(key) << 32);
            return select_value<4, true>(first, second, swar_mask(first, target), swar_mask(second, target));
        } else {
            return scalar_unroll(first, second, key);
        }
    }
}

static void prefetch_buckets(const Table& table, Key key) {
    __builtin_prefetch(&table.buckets[table.index1(key)], 0, 3);
    __builtin_prefetch(&table.buckets[table.index2(key)], 0, 3);
}

template <Kernel kernel, bool prefetch = false>
[[gnu::noinline]] static uint64_t batch(const Table& table, const Key* keys, size_t count,
                                         size_t distance, size_t zero) {
    uint64_t sum = 0;
    size_t i = 0;
    if constexpr (prefetch) {
        const size_t limit = count > distance ? count - distance : 0;
#pragma clang loop unroll(disable)
        for (; i < limit; ++i) {
            prefetch_buckets(table, keys[i + distance]);
            sum += lookup<kernel>(table, keys[i], zero);
        }
    }
#pragma clang loop unroll(disable)
    for (; i < count; ++i) sum += lookup<kernel>(table, keys[i], zero);
    asm volatile("" : : "r"(sum) : "memory");
    return sum;
}

template <Kernel kernel>
[[gnu::noinline]] static Key dependent(const Table& table, Key key, size_t count, size_t zero) {
#pragma clang loop unroll(disable)
    for (size_t i = 0; i < count; ++i) key = lookup<kernel>(table, key, zero);
    return key;
}

struct Variant {
    const char* name;
    uint64_t (*batch_run)(const Table&, const Key*, size_t, size_t, size_t);
    Key (*dep_run)(const Table&, Key, size_t, size_t);
    bool prefetch = false;
    bool control = false;
};

static constexpr std::array variants{
    Variant{"scalar-branch", batch<Kernel::branch>, dependent<Kernel::branch>},
    Variant{"scalar-loop", batch<Kernel::scalar_loop>, dependent<Kernel::scalar_loop>},
    Variant{"scalar-unroll", batch<Kernel::scalar_unroll>, dependent<Kernel::scalar_unroll>},
    Variant{"scalar-unroll-pf", batch<Kernel::scalar_unroll, true>, nullptr, true},
    Variant{"neon", batch<Kernel::neon>, dependent<Kernel::neon>},
    Variant{"neon-pf", batch<Kernel::neon, true>, nullptr, true},
    Variant{"scalar-index", batch<Kernel::scalar_index>, dependent<Kernel::scalar_index>},
    Variant{"neon-index", batch<Kernel::neon_index>, dependent<Kernel::neon_index>},
    Variant{"scalar-swar", batch<Kernel::scalar_swar>, dependent<Kernel::scalar_swar>},
    Variant{"parallel2", batch<Kernel::parallel2>, dependent<Kernel::parallel2>, false, true},
    Variant{"serial2", batch<Kernel::serial2>, dependent<Kernel::serial2>, false, true},
};

struct Case {
    const Variant* variant;
    size_t distance;
};

struct Queries {
    std::vector<Key> keys;
    uint64_t expected_sum = 0;

    Queries(const Table& table, int hit_pct, size_t length, std::mt19937_64& gen) : keys(length) {
        std::uniform_int_distribution<uint32_t> hits(1, table.size);
        std::uniform_int_distribution<uint32_t> misses(table.size + 1, UINT32_MAX);
        const size_t hit_count = length * hit_pct / 100;
        for (size_t i = 0; i < hit_count; ++i) {
            const auto id = hits(gen);
            keys[i] = key_for(id);
            expected_sum += table.next(id);
        }
        for (size_t i = hit_count; i < length; ++i) keys[i] = key_for(misses(gen));
        if (hit_pct == 50) std::shuffle(keys.begin(), keys.end(), gen);
    }
};

static void verify(const Table& table, size_t zero) {
    std::mt19937_64 gen(44209);
    std::uniform_int_distribution<uint32_t> hits(1, table.size);
    std::uniform_int_distribution<uint32_t> misses(table.size + 1, UINT32_MAX);
    for (unsigned i = 0; i < 8192; ++i) {
        const auto id = i % 2 == 0 ? hits(gen) : misses(gen);
        const auto key = key_for(id);
        const auto expected = id <= table.size ? table.next(id) : 0;
        for (const auto& variant : variants) {
            if (variant.batch_run(table, &key, 1, 32, zero) != expected) {
                throw std::runtime_error(std::string("lookup mismatch: ") + variant.name);
            }
        }
    }
}

using Clock = std::chrono::steady_clock;

static void record(uint64_t seed, size_t bytes, const Table& table, double primary_share,
                   const char* mode, int hits, const Case& test, int round, size_t count,
                   Clock::duration elapsed, uint64_t checksum) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    std::printf("%llu,%zu,%u,%.6f,%s,%d,%s,%zu,%d,%zu,%lld,%.6f,%llu\n",
                static_cast<unsigned long long>(seed), bytes, table.size, primary_share,
                mode, hits, test.variant->name, test.distance, round, count,
                static_cast<long long>(ns), static_cast<double>(ns) / count,
                static_cast<unsigned long long>(checksum));
}

static void run_batch(const Table& table, size_t bytes, double primary_share, uint64_t seed,
                      int hits, int rounds, const Queries& queries, std::vector<Case> tests,
                      std::mt19937_64& rng, size_t zero) {
    const size_t count = queries.keys.size();
    const size_t repeats = std::max(size_t{1}, (size_t{2} * MiB) / count);
    std::fprintf(stderr, "  batch %d%% hits, %zu keys per pass, %zu passes, %zu variants\n",
                 hits, count, repeats, tests.size());
    for (int round = -1; round < rounds; ++round) {
        std::shuffle(tests.begin(), tests.end(), rng);
        for (const auto& test : tests) {
            uint64_t sum = 0;
            const auto start = Clock::now();
            for (size_t pass = 0; pass < repeats; ++pass) {
                sum += test.variant->batch_run(table, queries.keys.data(), count, test.distance, zero);
            }
            const auto elapsed = Clock::now() - start;
            if (sum != queries.expected_sum * repeats) {
                throw std::runtime_error(std::string("batch checksum mismatch: ") + test.variant->name);
            }
            if (round >= 0) record(seed, bytes, table, primary_share, "batch", hits, test,
                                   round, count * repeats, elapsed, sum);
        }
        std::fflush(stdout);
    }
}

static void run_dependent(const Table& table, size_t bytes, double primary_share, uint64_t seed,
                          int rounds, std::mt19937_64& rng, size_t zero) {
    const size_t count = MiB;
    std::vector<Case> tests;
    for (const auto& variant : variants) {
        if (variant.dep_run != nullptr) tests.push_back({&variant, 0});
    }
    std::fprintf(stderr, "  dependent 100%% hits, %zu lookups, %zu variants\n", count, tests.size());
    for (int round = -1; round < rounds; ++round) {
        const auto id = 1 + (size_t(round + 1) * 104729) % table.size;
        const auto start_key = key_for(static_cast<uint32_t>(id));
        const auto expected = key_for(static_cast<uint32_t>(1 + (id - 1 + count) % table.size));
        std::shuffle(tests.begin(), tests.end(), rng);
        for (const auto& test : tests) {
            const auto start = Clock::now();
            const auto actual = test.variant->dep_run(table, start_key, count, zero);
            const auto elapsed = Clock::now() - start;
            if (actual != expected) {
                throw std::runtime_error(std::string("dependent chain mismatch: ") + test.variant->name);
            }
            if (round >= 0) record(seed, bytes, table, primary_share, "dependent", 100, test,
                                   round, count, elapsed, actual);
        }
        std::fflush(stdout);
    }
}

static void run_scaling(const Table& table, size_t bytes, double primary_share, uint64_t seed,
                        int rounds, size_t distance, size_t zero, std::mt19937_64& rng) {
    const Queries queries(table, 50, bytes / 64, rng);
    const size_t count = queries.keys.size();
    constexpr size_t passes = 2;
    std::vector<Case> prefetch_cases;
    for (const auto& variant : variants) {
        if (variant.prefetch) prefetch_cases.push_back({&variant, distance});
    }
    for (const int workers : {1, 2, 4, 8}) {
        std::fprintf(stderr, "  scaling 50%% hits, %d workers\n", workers);
        std::vector<Case> schedule;
        for (int round = -1; round < rounds; ++round) {
            std::shuffle(prefetch_cases.begin(), prefetch_cases.end(), rng);
            schedule.insert(schedule.end(), prefetch_cases.begin(), prefetch_cases.end());
        }
        std::barrier gate(workers + 1);
        std::vector<uint64_t> checksums(workers);
        std::vector<int> qos_errors(workers);
        std::vector<std::jthread> threads;
        threads.reserve(workers);
        for (int worker = 0; worker < workers; ++worker) {
            threads.emplace_back([&, worker] {
                qos_errors[worker] = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
                const auto slice = count / workers;
                const auto* keys = queries.keys.data() + worker * slice;
                for (const auto& test : schedule) {
                    gate.arrive_and_wait();
                    uint64_t checksum = 0;
                    for (size_t pass = 0; pass < passes; ++pass) {
                        checksum += test.variant->batch_run(table, keys, slice, test.distance, zero);
                    }
                    checksums[worker] = checksum;
                    gate.arrive_and_wait();
                }
            });
        }
        const auto mode = "batch-" + std::to_string(workers) + "t";
        bool passed = true;
        for (size_t i = 0; i < schedule.size(); ++i) {
            const auto start = Clock::now();
            gate.arrive_and_wait();
            gate.arrive_and_wait();
            const auto elapsed = Clock::now() - start;
            const auto checksum = std::accumulate(checksums.begin(), checksums.end(), uint64_t{0});
            passed &= checksum == queries.expected_sum * passes;
            const int round = static_cast<int>(i / prefetch_cases.size()) - 1;
            if (round >= 0) record(seed, bytes, table, primary_share, mode.c_str(), 50,
                                   schedule[i], round, count * passes, elapsed, checksum);
        }
        threads.clear();
        if (!passed) throw std::runtime_error("scaling checksum mismatch");
        if (std::ranges::any_of(qos_errors, [](int error) { return error != 0; })) {
            throw std::runtime_error("worker pthread_set_qos_class_self_np failed");
        }
        std::fflush(stdout);
    }
}

int main(int argc, char** argv) try {
    bool pilot = false;
    bool scaling = false;
    uint64_t seed = 20261202;
    size_t only_kib = 0;
    size_t distance = 32;
    int rounds = 7;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--pilot") {
            pilot = true;
        } else if (arg == "--scaling") {
            scaling = true;
        } else if (i + 1 < argc && arg == "--seed") {
            seed = std::stoull(argv[++i]);
        } else if (i + 1 < argc && arg == "--kib") {
            only_kib = std::stoull(argv[++i]);
        } else if (i + 1 < argc && arg == "--distance") {
            distance = std::stoull(argv[++i]);
        } else if (i + 1 < argc && arg == "--rounds") {
            rounds = std::stoi(argv[++i]);
        } else {
            throw std::runtime_error("usage: bench [--pilot | --scaling] [--seed N] [--kib N] [--distance N] [--rounds N]");
        }
    }
    if ((pilot && scaling) || rounds < 1 || distance < 1 ||
        (only_kib != 0 && (!std::has_single_bit(only_kib) || only_kib > 512 * 1024))) {
        throw std::runtime_error("invalid rounds, prefetch distance, or table size in KiB");
    }
    const int qos = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    if (qos != 0) throw std::runtime_error("pthread_set_qos_class_self_np failed");

    std::vector<size_t> sizes{32, 2048, 32768, 262144};
    if (pilot) sizes = {262144};
    if (scaling) sizes = {524288};
    if (only_kib != 0) sizes = {only_kib};
    // Keep the zero-valued input to the dependency controls opaque to the compiler.
    size_t zero = 0;
    asm volatile("" : "+r"(zero));
    std::printf("seed,table_bytes,keys,primary_hit_share,mode,hits_pct,variant,prefetch_distance,round,"
                "lookups,elapsed_ns,ns_per_lookup,checksum\n");

    for (const auto kib : sizes) {
        const size_t bytes = kib * 1024;
        std::mt19937_64 rng(seed ^ bytes);
        Table table(bytes, rng());
        std::fprintf(stderr, "building %zu KiB table, seed %llu, %u keys\n", kib,
                     static_cast<unsigned long long>(seed), table.size);
        table.fill(rng);
        verify(table, zero);
        const auto primary_share = table.primary_share();
        if (scaling) {
            run_scaling(table, bytes, primary_share, seed, rounds, distance, zero, rng);
            continue;
        }
        const size_t query_count = std::max(size_t{8192}, bytes / 64);
        for (int hits : {0, 50, 100}) {
            if (pilot && hits != 50) continue;
            Queries queries(table, hits, query_count, rng);
            std::vector<Case> tests;
            for (const auto& variant : variants) {
                if (pilot) {
                    const std::string_view name(variant.name);
                    if (name == "scalar-unroll" || name == "neon") tests.push_back({&variant, 0});
                    if (variant.prefetch) {
                        for (size_t ahead : {4, 8, 16, 32, 64, 128, 256}) tests.push_back({&variant, ahead});
                    }
                } else if (!variant.control || hits == 100) {
                    tests.push_back({&variant, variant.prefetch ? distance : 0});
                }
            }
            run_batch(table, bytes, primary_share, seed, hits, rounds, queries, tests, rng, zero);
        }
        if (!pilot) run_dependent(table, bytes, primary_share, seed, rounds, rng, zero);
    }
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
