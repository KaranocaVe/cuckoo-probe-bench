#include "kernels.hpp"
#include "workload.hpp"

#include <atomic>
#include <barrier>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <latch>
#include <thread>

#if defined(__APPLE__)
#include <pthread.h>
#endif

namespace {
using namespace cuckoo;
using Clock = std::chrono::steady_clock;

constexpr auto usage = R"(Usage: cuckoo-bench [options]
  --mode batch|dependent       Independent queries or a result-dependent chain (batch)
  --kib N                      Power-of-two table size in KiB (32)
  --load N                     Occupied slot percentage, 1–95 (85)
  --hits N                     Batch hit percentage, 0–100 (50)
  --distribution NAME          uniform, hotspot, or bucket-local (uniform)
  --queries N                  Queries per measured round (max(2097152, table bytes / 64))
  --threads N                  Batch worker threads, 1–64 (1)
  --distance N                 Software prefetch lookahead in queries (32)
  --rounds N                   Measured rounds after one discarded warmup (7)
  --seed N                     Table and query seed (20261202)
  --variant NAME               Run only these variants (repeatable)
  --list-variants              List kernels available on this architecture
  --help                       Print usage
Dependent mode uses a single thread, uniform traversal and 100% hits.
)";

struct Options {
    size_t kib = 32;
    size_t queries = 0;
    size_t distance = 32;
    unsigned load = 85;
    unsigned hits = 50;
    unsigned threads = 1;
    unsigned rounds = 7;
    uint64_t seed = 20261202;
    Distribution distribution = Distribution::uniform;
    bool dependent = false;
    bool hits_set = false;
    std::vector<std::string_view> selected;
};

template <class T> T number(std::string_view argument, std::string_view flag) {
    T value{};
    const auto [end, ec] =
        std::from_chars(argument.data(), argument.data() + argument.size(), value);
    if (ec != std::errc{} || end != argument.data() + argument.size()) {
        throw std::invalid_argument("invalid integer for " + std::string(flag));
    }
    return value;
}

Options read_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--help") {
            std::cout << usage;
            std::exit(0);
        }
        if (flag == "--list-variants") {
            for (const auto& variant : variants()) {
                std::cout << variant.name << '\t' << (variant.prefetch ? "prefetch" : "batch")
                          << (variant.dep_run ? ",dependent" : "") << '\n';
            }
            std::exit(0);
        }
        if (i + 1 == argc)
            throw std::invalid_argument("missing value for " + std::string(flag));
        const std::string_view arg = argv[++i];
        if (flag == "--mode") {
            if (arg != "batch" && arg != "dependent")
                throw std::invalid_argument("unknown mode");
            options.dependent = arg == "dependent";
        } else if (flag == "--kib") {
            options.kib = number<size_t>(arg, flag);
        } else if (flag == "--load") {
            options.load = number<unsigned>(arg, flag);
        } else if (flag == "--hits") {
            options.hits = number<unsigned>(arg, flag);
            options.hits_set = true;
        } else if (flag == "--distribution") {
            if (arg == "uniform")
                options.distribution = Distribution::uniform;
            else if (arg == "hotspot")
                options.distribution = Distribution::hotspot;
            else if (arg == "bucket-local")
                options.distribution = Distribution::bucket_local;
            else
                throw std::invalid_argument("unknown distribution");
        } else if (flag == "--threads") {
            options.threads = number<unsigned>(arg, flag);
        } else if (flag == "--queries") {
            options.queries = number<size_t>(arg, flag);
            if (options.queries == 0)
                throw std::invalid_argument("--queries must be positive");
        } else if (flag == "--distance") {
            options.distance = number<size_t>(arg, flag);
        } else if (flag == "--rounds") {
            options.rounds = number<unsigned>(arg, flag);
        } else if (flag == "--seed") {
            options.seed = number<uint64_t>(arg, flag);
        } else if (flag == "--variant") {
            options.selected.push_back(arg);
        } else {
            throw std::invalid_argument("unknown option: " + std::string(flag));
        }
    }
    if (!std::has_single_bit(options.kib) || options.kib > 512 * 1024 || options.load < 1 ||
        options.load > 95 || options.hits > 100 || options.distance == 0 || options.rounds == 0 ||
        options.rounds > 10000 || options.threads == 0 || options.threads > 64 ||
        options.queries > 64 * MiB) {
        throw std::invalid_argument("option out of range");
    }
    if (options.dependent) {
        if (options.threads != 1 || options.distribution != Distribution::uniform ||
            (options.hits_set && options.hits != 100)) {
            throw std::invalid_argument(
                "dependent mode requires one thread, uniform distribution and 100% hits");
        }
        options.hits = 100;
    }
    if (options.queries == 0)
        options.queries = std::max(2 * MiB, options.kib * 16);
    if (options.queries < options.threads)
        throw std::invalid_argument("fewer queries than threads");
    return options;
}

std::vector<const Variant*> select_variants(const Options& options) {
    const auto available = variants();
    std::vector<const Variant*> selected;
    for (const auto name : options.selected) {
        const auto match =
            std::ranges::find_if(available, [name](const auto& v) { return name == v.name; });
        if (match == available.end() || (options.dependent && !match->dep_run)) {
            throw std::invalid_argument("variant unavailable in this mode: " + std::string(name));
        }
    }
    for (const auto& variant : available) {
        if ((!options.dependent || variant.dep_run) &&
            (options.selected.empty() ||
             std::ranges::find(options.selected, variant.name) != options.selected.end())) {
            selected.push_back(&variant);
        }
    }
    return selected;
}

void request_latency_qos() {
#if defined(__APPLE__)
    if (pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) != 0) {
        std::fputs("warning: could not request USER_INTERACTIVE QoS\n", stderr);
    }
#endif
}

struct Measurement {
    Clock::duration elapsed;
    uint64_t checksum;
};

Measurement batch(const Options& options, const Variant& variant, const Table& table,
                  const Queries& queries, size_t zero) {
    const auto count = queries.keys.size();
    if (options.threads == 1) {
        const auto start = Clock::now();
        const auto value =
            variant.batch_run(table, queries.keys.data(), count, options.distance, zero);
        return {Clock::now() - start, value};
    }

    std::latch launched(1);
    std::barrier gate(static_cast<ptrdiff_t>(options.threads) + 1);
    std::atomic<bool> abort_launch = false;
    std::vector<uint64_t> sums(options.threads);
    std::vector<std::thread> threads;
    threads.reserve(options.threads);
    try {
        for (unsigned i = 0; i < options.threads; ++i) {
            threads.emplace_back([&, i] {
                request_latency_qos();
                launched.wait();
                if (abort_launch.load(std::memory_order_relaxed))
                    return;
                const auto begin = count * i / options.threads;
                const auto end = count * (i + 1) / options.threads;
                gate.arrive_and_wait();
                sums[i] = variant.batch_run(table, queries.keys.data() + begin, end - begin,
                                            options.distance, zero);
                gate.arrive_and_wait();
            });
        }
    } catch (...) {
        abort_launch.store(true, std::memory_order_relaxed);
        launched.count_down();
        for (auto& thread : threads)
            thread.join();
        throw;
    }
    launched.count_down();
    const auto start = Clock::now();
    gate.arrive_and_wait();
    gate.arrive_and_wait();
    const auto elapsed = Clock::now() - start;
    for (auto& thread : threads)
        thread.join();
    return {elapsed, std::accumulate(sums.begin(), sums.end(), uint64_t{0})};
}

void record(const Options& options, const Table& table, double primary_share,
            const Variant& variant, unsigned round, Measurement result) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(result.elapsed).count();
    std::cout << options.seed << ',' << options.kib * 1024 << ',' << table.size << ','
              << options.load << ',' << std::fixed << std::setprecision(6) << primary_share << ','
              << (options.dependent ? "dependent" : "batch") << ',' << options.hits << ','
              << name(options.distribution) << ',' << options.threads << ',' << variant.name << ','
              << (variant.prefetch ? options.distance : 0) << ',' << round << ',' << options.queries
              << ',' << ns << ',' << static_cast<double>(ns) / static_cast<double>(options.queries)
              << ',' << result.checksum << '\n';
}

void run(const Options& options) {
    auto selected = select_variants(options);
    auto rng = std::mt19937_64(options.seed ^ (options.kib * 1024));
    const auto table = build_table(options.kib * 1024, options.load, rng);
    const auto primary_share = table.primary_share();
    const auto zero = opaque_zero();
    const auto queries = options.dependent ? Queries{}
                                           : make_queries(table, options.hits, options.queries,
                                                          options.distribution, rng);

    std::cout
        << "seed,table_bytes,keys,load_pct,primary_hit_share,mode,hits_pct,distribution,threads,"
           "variant,prefetch_distance,round,lookups,elapsed_ns,ns_per_lookup,checksum\n";
    for (unsigned round = 0; round <= options.rounds; ++round) {
        shuffle(selected, rng);
        const auto start_id = static_cast<uint32_t>(1 + sample(rng, table.size));
        const auto expected =
            options.dependent
                ? key_for(static_cast<uint32_t>(1 + (start_id - 1 + options.queries) % table.size))
                : queries.expected_sum;
        for (const auto* variant : selected) {
            Measurement result{};
            if (options.dependent) {
                const auto key = key_for(start_id);
                const auto start = Clock::now();
                const auto value = variant->dep_run(table, key, options.queries, zero);
                result = {Clock::now() - start, value};
            } else {
                result = batch(options, *variant, table, queries, zero);
            }
            if (result.checksum != expected) {
                throw std::runtime_error("checksum mismatch for " + std::string(variant->name));
            }
            if (round > 0)
                record(options, table, primary_share, *variant, round - 1, result);
        }
    }
}
} // namespace

int main(int argc, char** argv) try {
    const auto options = read_options(argc, argv);
    request_latency_qos();
    run(options);
    return 0;
} catch (const std::exception& error) {
    std::cerr << "cuckoo-bench: " << error.what() << '\n';
    return 1;
}
