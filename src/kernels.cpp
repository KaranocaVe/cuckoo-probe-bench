#include "kernels.hpp"

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__x86_64__)
#include <emmintrin.h>
#else
#error "This benchmark supports little-endian AArch64 and x86-64"
#endif

#include <array>
#include <cstring>

#if defined(__clang__)
#define CUCKOO_UNROLL _Pragma("clang loop unroll(full)")
#define CUCKOO_NO_UNROLL _Pragma("clang loop unroll(disable)")
#else
#define CUCKOO_UNROLL _Pragma("GCC unroll 4")
#define CUCKOO_NO_UNROLL _Pragma("GCC unroll 1")
#endif

namespace cuckoo {
namespace {
static_assert(std::endian::native == std::endian::little);

enum class Kernel {
    branch,
    scalar_loop,
    scalar_unroll,
    scalar_index,
    simd,
    simd_index,
    parallel2,
    serial2,
    scalar_swar
};

static Value branch_lookup(const Table& table, Key key) {
    const auto& first = table.buckets[table.index1(key)];
    CUCKOO_UNROLL
    for (unsigned i = 0; i < slots; ++i) {
        if (first.keys[i] == key)
            return first.values[i];
    }
    const auto& second = table.buckets[table.index2(key)];
    CUCKOO_UNROLL
    for (unsigned i = 0; i < slots; ++i) {
        if (second.keys[i] == key)
            return second.values[i];
    }
    return 0;
}

static Value scalar_loop(const Bucket& first, const Bucket& second, Key key) {
    Value result = 0;
    CUCKOO_NO_UNROLL
    for (unsigned i = 0; i < slots; ++i) {
        result |= first.values[i] & (0u - uint32_t(first.keys[i] == key));
        result |= second.values[i] & (0u - uint32_t(second.keys[i] == key));
    }
    return result;
}

static Value scalar_unroll(const Bucket& first, const Bucket& second, Key key) {
    Value result = 0;
    CUCKOO_UNROLL
    for (unsigned i = 0; i < slots; ++i) {
        result |= first.values[i] & (0u - uint32_t(first.keys[i] == key));
        result |= second.values[i] & (0u - uint32_t(second.keys[i] == key));
    }
    return result;
}

static uint32_t scalar_mask(const Bucket& bucket, Key key) {
    uint32_t mask = 0;
    CUCKOO_UNROLL
    for (unsigned i = 0; i < slots; ++i)
        mask |= uint32_t(bucket.keys[i] == key) << i;
    return mask;
}

#if defined(__aarch64__)
using Vector = uint32x4_t;
constexpr auto simd_name = "neon";
constexpr auto simd_pf_name = "neon-pf";
constexpr auto simd_index_name = "neon-index";
constexpr unsigned simd_index_shift = 4;
static Vector broadcast(Key key) { return vdupq_n_u32(key); }
static uint64_t simd_mask(const Bucket& bucket, Vector target) {
    const auto equal = vceqq_u32(vld1q_u32(bucket.keys), target);
    return vget_lane_u64(vreinterpret_u64_u16(vshrn_n_u32(equal, 16)), 0);
}

static Value simd_lookup(const Bucket& first, const Bucket& second, Key key) {
    const auto target = broadcast(key);
    const auto value1 =
        vandq_u32(vceqq_u32(vld1q_u32(first.keys), target), vld1q_u32(first.values));
    const auto value2 =
        vandq_u32(vceqq_u32(vld1q_u32(second.keys), target), vld1q_u32(second.values));
    return vaddvq_u32(vorrq_u32(value1, value2));
}

#elif defined(__x86_64__)
using Vector = __m128i;
constexpr auto simd_name = "sse2";
constexpr auto simd_pf_name = "sse2-pf";
constexpr auto simd_index_name = "sse2-index";
constexpr unsigned simd_index_shift = 0;

static Vector broadcast(Key key) { return _mm_set1_epi32(std::bit_cast<int32_t>(key)); }

static Vector load_vector(const uint32_t* data) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i_u*>(data));
}

static uint32_t simd_mask(const Bucket& bucket, Vector target) {
    const auto eq = _mm_cmpeq_epi32(load_vector(bucket.keys), target);
    return static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(eq)));
}

static Value simd_lookup(const Bucket& first, const Bucket& second, Key key) {
    const auto target = broadcast(key);
    const auto value1 =
        _mm_and_si128(_mm_cmpeq_epi32(load_vector(first.keys), target), load_vector(first.values));
    const auto value2 = _mm_and_si128(_mm_cmpeq_epi32(load_vector(second.keys), target),
                                      load_vector(second.values));
    auto value = _mm_or_si128(value1, value2);
    value = _mm_or_si128(value, _mm_srli_si128(value, 8));
    value = _mm_or_si128(value, _mm_srli_si128(value, 4));
    return static_cast<Value>(_mm_cvtsi128_si32(value));
}
#endif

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
    if constexpr (swap_lane_bits)
        slot = ((slot & 1u) << 1) | (slot >> 1);
    const auto& bucket = m1 != 0 ? first : second;
    return bucket.values[slot] & (0u - uint32_t(match != 0));
}

static size_t controlled_index(size_t index, Key dependency, size_t zero) {
    // The harness passes zero at run time. Both controls execute the same two
    // ALU operations and access the same addresses. Only the ready time of
    // dependency (the query key or a loaded key from bucket 1) changes.
    size_t result;
#if defined(__aarch64__)
    asm("and %w[out], %w[dep], %w[zero]\n\tadd %[out], %[out], %[index]"
        : [out] "=&r"(result)
        : [dep] "r"(dependency), [zero] "r"(zero), [index] "r"(index));
#elif defined(__x86_64__)
    asm("and %[zero], %[out]\n\tadd %[index], %[out]"
        : [out] "=&r"(result)
        : "0"(size_t(dependency)), [zero] "r"(zero), [index] "r"(index)
        : "cc");
#endif
    return result;
}

template <Kernel kernel> static Value lookup(const Table& table, Key key, size_t zero) {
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
        } else if constexpr (kernel == Kernel::simd) {
            return simd_lookup(first, second, key);
        } else if constexpr (kernel == Kernel::scalar_index) {
            return select_value<0>(first, second, scalar_mask(first, key),
                                   scalar_mask(second, key));
        } else if constexpr (kernel == Kernel::simd_index) {
            const auto target = broadcast(key);
            return select_value<simd_index_shift>(first, second, simd_mask(first, target),
                                                  simd_mask(second, target));
        } else if constexpr (kernel == Kernel::scalar_swar) {
            const uint64_t target = uint64_t(key) | (uint64_t(key) << 32);
            return select_value<4, true>(first, second, swar_mask(first, target),
                                         swar_mask(second, target));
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
        CUCKOO_NO_UNROLL
        for (; i < limit; ++i) {
            prefetch_buckets(table, keys[i + distance]);
            sum += lookup<kernel>(table, keys[i], zero);
        }
    }
    CUCKOO_NO_UNROLL
    for (; i < count; ++i)
        sum += lookup<kernel>(table, keys[i], zero);
    asm volatile("" : : "r"(sum) : "memory");
    return sum;
}

template <Kernel kernel>
[[gnu::noinline]] static Key dependent(const Table& table, Key key, size_t count, size_t zero) {
    CUCKOO_NO_UNROLL
    for (size_t i = 0; i < count; ++i)
        key = lookup<kernel>(table, key, zero);
    return key;
}

static constexpr std::array kernels{
    Variant{"scalar-branch", batch<Kernel::branch>, dependent<Kernel::branch>},
    Variant{"scalar-loop", batch<Kernel::scalar_loop>, dependent<Kernel::scalar_loop>},
    Variant{"scalar-unroll", batch<Kernel::scalar_unroll>, dependent<Kernel::scalar_unroll>},
    Variant{"scalar-unroll-pf", batch<Kernel::scalar_unroll, true>, nullptr, true},
    Variant{simd_name, batch<Kernel::simd>, dependent<Kernel::simd>},
    Variant{simd_pf_name, batch<Kernel::simd, true>, nullptr, true},
    Variant{"scalar-index", batch<Kernel::scalar_index>, dependent<Kernel::scalar_index>},
    Variant{simd_index_name, batch<Kernel::simd_index>, dependent<Kernel::simd_index>},
    Variant{"scalar-swar", batch<Kernel::scalar_swar>, dependent<Kernel::scalar_swar>},
    Variant{"parallel2", batch<Kernel::parallel2>, dependent<Kernel::parallel2>, false, true},
    Variant{"serial2", batch<Kernel::serial2>, dependent<Kernel::serial2>, false, true},
};

} // namespace

std::span<const Variant> variants() { return kernels; }

size_t opaque_zero() {
    size_t zero = 0;
    asm volatile("" : "+r"(zero));
    return zero;
}

} // namespace cuckoo
