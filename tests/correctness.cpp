#include "kernels.hpp"
#include "workload.hpp"

#include <iostream>
#include <unordered_map>

namespace {
using namespace cuckoo;

void require(bool passed, const std::string& message) {
    if (!passed)
        throw std::runtime_error(message);
}

void check_key(const Table& table, Key key, Value expected) {
    const auto zero = opaque_zero();
    for (const auto& variant : variants()) {
        require(variant.batch_run(table, &key, 1, 32, zero) == expected,
                std::string(variant.name) + ": wrong lookup for key " + std::to_string(key));
    }
}

void slots_and_masks() {
    const auto zero = opaque_zero();
    const Key key = 0x80000000U;
    for (bool secondary : {false, true}) {
        for (unsigned slot = 0; slot < slots; ++slot) {
            Table table(1024, 0x12345, 50);
            auto& bucket = table.buckets[secondary ? table.index2(key) : table.index1(key)];
            bucket.keys[slot] = key;
            bucket.values[slot] = UINT32_MAX;
            // SWAR subtraction can flag the upper word when its XOR difference is one.
            if (slot % 2 == 0) {
                bucket.keys[slot + 1] = key ^ 1U;
                bucket.values[slot + 1] = 7;
            }
            check_key(table, key, UINT32_MAX);
            check_key(table, UINT32_MAX, 0);
            check_key(table, 0, 0);
            for (const auto& variant : variants()) {
                require(variant.batch_run(table, nullptr, 0, 1, zero) == 0, "zero-length batch");
            }
        }
    }
}

void table_invariants() {
    for (const auto seed : {1U, 42U, 20261202U}) {
        for (const auto load : {1U, 50U, 75U, 85U, 90U, 95U}) {
            std::mt19937_64 rng(seed);
            const auto table = build_table(16 * 1024, load, rng);
            std::unordered_map<Key, Value> reference;
            for (size_t index = 0; index < table.buckets.size(); ++index) {
                const auto& bucket = table.buckets[index];
                for (unsigned slot = 0; slot < slots; ++slot) {
                    const auto key = bucket.keys[slot];
                    if (key == 0) {
                        require(bucket.values[slot] == 0, "empty slot has a payload");
                        continue;
                    }
                    require(table.index1(key) == index || table.index2(key) == index,
                            "illegal placement");
                    require(reference.emplace(key, bucket.values[slot]).second, "duplicate key");
                }
            }
            require(reference.size() == table.size, "wrong number of inserted keys");
            for (uint32_t id = 1; id <= table.size; ++id) {
                require(reference.at(key_for(id)) == table.next(id),
                        "value changed during placement");
                check_key(table, key_for(id), table.next(id));
            }
            for (uint32_t offset = 1; offset <= 64; ++offset) {
                check_key(table, key_for(table.size + offset), 0);
            }
        }
    }
}

void workload_checks() {
    std::mt19937_64 rng(721);
    const auto table = build_table(4096, 85, rng);
    const auto zero = opaque_zero();
    std::unordered_map<Key, Value> reference;
    for (uint32_t id = 1; id <= table.size; ++id)
        reference.emplace(key_for(id), table.next(id));

    for (auto distribution :
         {Distribution::uniform, Distribution::hotspot, Distribution::bucket_local}) {
        for (unsigned hits : {0, 1, 10, 50, 90, 99, 100}) {
            for (size_t count : {1, 15, 32, 33, 101, 4097}) {
                const auto queries = make_queries(table, hits, count, distribution, rng);
                size_t observed_hits = 0;
                uint64_t sum = 0;
                for (Key key : queries.keys) {
                    if (auto found = reference.find(key); found != reference.end()) {
                        ++observed_hits;
                        sum += found->second;
                    }
                }
                require(observed_hits == count * hits / 100, "incorrect hit count");
                require(sum == queries.expected_sum, "incorrect reference sum");
                if (distribution == Distribution::bucket_local) {
                    require(std::ranges::is_sorted(queries.keys, {},
                                                   [&table](Key key) { return table.index1(key); }),
                            "bucket-local queries are out of order");
                }
                for (const auto& variant : variants()) {
                    for (size_t distance : {1, 16, 32, 64, 4096}) {
                        require(variant.batch_run(table, queries.keys.data(), count, distance,
                                                  zero) == sum,
                                std::string(variant.name) + ": batch or prefetch tail mismatch");
                    }
                }
            }
        }
    }
}

void chain_checks() {
    std::mt19937_64 rng(515);
    const auto table = build_table(8192, 85, rng);
    const auto zero = opaque_zero();
    for (const auto& variant : variants()) {
        if (!variant.dep_run)
            continue;
        for (size_t count :
             {size_t{0}, size_t{1}, size_t{11}, size_t(table.size), size_t(table.size) * 2 + 43}) {
            for (const uint32_t id : {1U, 33U, table.size}) {
                const auto expected =
                    key_for(static_cast<uint32_t>(1 + (id - 1 + count) % table.size));
                require(variant.dep_run(table, key_for(id), count, zero) == expected,
                        std::string(variant.name) + ": dependency chain mismatch");
            }
        }
    }
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 2)
        throw std::invalid_argument("expected a test case");
    const std::string_view test = argv[1];
    if (test == "slots")
        slots_and_masks();
    else if (test == "table")
        table_invariants();
    else if (test == "workloads")
        workload_checks();
    else if (test == "chain")
        chain_checks();
    else
        throw std::invalid_argument("unknown test case");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
