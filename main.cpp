#include "radix_sort.h"
#include "joulesort.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;

struct Options {
    std::string command;
    joulesort::Tuning tuning;
    unsigned bits = 64, threads = 0, repeats = 3;
    size_t count = 1000000, memory_mib = 1024;
    bool signed_values = false, big_endian = false;
    std::vector<std::string> files;
};

void usage() {
    std::cout << "Usage:\n"
        "  intsort sort [options] INPUT OUTPUT\n"
        "  intsort joulesort [--threads N] [--memory-mib N] INPUT OUTPUT\n"
        "  intsort bench [options]\n\n"
        "Sort raw fixed-width integers in ascending numeric order.\n"
        "  --bits N       Integer width: 8, 16, 32, 64 (default: 64)\n"
        "  --signed       Interpret two's-complement signed integers\n"
        "  --big-endian   Read/write big-endian files (sort only; default: little-endian)\n"
        "  --threads N    Worker limit, 1..256 (default: performance-core count)\n"
        "  --memory-mib N JouleSort leaf memory in MiB (default: 1024)\n"
        "  JouleSort tuning options:\n"
        "  --ranges N             First-pass two-byte ranges (1..4096, default: auto)\n"
        "  --partition-threads N  Partition workers including writer (default: inherit --threads)\n"
        "  --gather-threads N     Gather workers (default: inherit --threads)\n"
        "  --block-mib N          Partition and gather block size (1..256, default: 8)\n"
        "  --spill-buffer-mib N   Total partition write buffers (1..4096, default: 64)\n"
        "  --spill-writers N      Threads copying and flushing spill buffers (1..64, default: 4)\n"
        "  --no-reuse-leaf-buffers  Allocate leaf arrays per leaf (also disables prefetch)\n"
        "  --no-prefetch-leaves   Do not read the next leaf while sorting this one\n"
        "  --no-async-output      Write sorted blocks from the sorting thread\n"
        "  --temp-dir DIR         Write spill files in DIR (default: beside the output)\n"
        "  --io-qos CLASS         Scheduling class for I/O helper threads on macOS:\n"
        "                         default, utility or background (default: default)\n"
        "  --uncached-input       Request macOS F_NOCACHE on the source file\n"
        "  --uncached-spills      Request F_NOCACHE on spill files (default on macOS)\n"
        "  --uncached-output      Request F_NOCACHE on the sorted output (default on macOS)\n"
        "  --cached-spills        Use the file cache for spill files\n"
        "  --cached-output        Use the file cache for the sorted output\n"
        "  --full-sync            Require macOS F_FULLFSYNC before publishing output\n"
        "  --consume-input        DESTROY the input while spilling to save disk space\n"
        "                         (Indy only; the input is left empty)\n"
        "  --stats                Print phase times and spill counters\n"
        "  --count N      Benchmark element count (default: 1000000)\n"
        "  --repeats N    Benchmark repetitions, 1..100 (default: 3)\n"
        "  --             End options (for filenames beginning with '-')\n";
}

size_t number(std::string_view s, const std::string& flag) {
    size_t value = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (error != std::errc{} || end != s.data() + s.size() || s.empty() || value == 0)
        throw std::invalid_argument(flag + " requires a positive integer");
    return value;
}

Options parse(int argc, char** argv) {
    Options o;
#ifdef __APPLE__
    // A 1 TB sort cannot benefit from the file cache; bypass it for spills and output.
    o.tuning.uncached_spills = o.tuning.uncached_output = true;
#endif
    if (argc < 2) throw std::invalid_argument("expected 'sort', 'bench', or 'joulesort'; use --help");
    o.command = argv[1];
    if (o.command != "sort" && o.command != "bench" && o.command != "joulesort")
        throw std::invalid_argument("expected 'sort', 'bench', or 'joulesort'");
    bool positional = false;
    for (int i = 2; i < argc; ++i) {
        const std::string flag = argv[i];
        if (positional) { o.files.push_back(flag); continue; }
        if (flag == "--") { positional = true; continue; }
        if (o.command == "joulesort" &&
            (flag == "--bits" || flag == "--signed" || flag == "--big-endian"))
            throw std::invalid_argument(flag + " is only for integer sorting");
        if (o.command == "joulesort") {
            if (flag == "--uncached-input") { o.tuning.uncached_input = true; continue; }
            if (flag == "--uncached-spills") { o.tuning.uncached_spills = true; continue; }
            if (flag == "--uncached-output") { o.tuning.uncached_output = true; continue; }
            if (flag == "--full-sync") { o.tuning.full_sync = true; continue; }
            if (flag == "--consume-input") { o.tuning.consume_input = true; continue; }
            if (flag == "--temp-dir") {
                if (i + 1 >= argc) throw std::runtime_error("--temp-dir needs a directory");
                o.tuning.temp_dir = argv[++i];
                continue;
            }
            if (flag == "--stats") { o.tuning.stats = true; continue; }
            if (flag == "--reuse-leaf-buffers") { o.tuning.reuse_leaf_buffers = true; continue; }
            if (flag == "--prefetch-leaves") { o.tuning.prefetch_leaves = true; continue; }
            if (flag == "--async-output") { o.tuning.async_output = true; continue; }
            if (flag == "--no-reuse-leaf-buffers") {
                o.tuning.reuse_leaf_buffers = o.tuning.prefetch_leaves = false;
                continue;
            }
            if (flag == "--no-prefetch-leaves") { o.tuning.prefetch_leaves = false; continue; }
            if (flag == "--no-async-output") { o.tuning.async_output = false; continue; }
            if (flag == "--io-qos") {
                if (i + 1 >= argc) throw std::runtime_error("--io-qos needs a value");
                const std::string value = argv[++i];
                if (value == "default") o.tuning.io_qos = 0;
                else if (value == "utility") o.tuning.io_qos = 1;
                else if (value == "background") o.tuning.io_qos = 2;
                else throw std::runtime_error("--io-qos must be default, utility or background");
                continue;
            }
            if (flag == "--cached-spills") { o.tuning.uncached_spills = false; continue; }
            if (flag == "--cached-output") { o.tuning.uncached_output = false; continue; }
            auto parameter = [&](unsigned& value, unsigned limit) {
                if (++i == argc) throw std::invalid_argument("missing value for " + flag);
                const size_t n = number(argv[i], flag);
                if (n > limit) throw std::invalid_argument(flag + " exceeds " + std::to_string(limit));
                value = static_cast<unsigned>(n);
            };
            if (flag == "--ranges") { parameter(o.tuning.ranges, 4096); continue; }
            if (flag == "--partition-threads") { parameter(o.tuning.partition_workers, 256); continue; }
            if (flag == "--gather-threads") { parameter(o.tuning.gather_workers, 256); continue; }
            if (flag == "--block-mib") { parameter(o.tuning.block_mib, 256); continue; }
            if (flag == "--spill-buffer-mib") { parameter(o.tuning.spill_buffer_mib, 4096); continue; }
            if (flag == "--spill-writers") { parameter(o.tuning.spill_writers, 64); continue; }
        }
        if (flag == "--signed") { o.signed_values = true; continue; }
        if (flag == "--big-endian") { o.big_endian = true; continue; }
        if (flag == "--bits" || flag == "--threads" || flag == "--count" || flag == "--repeats" || flag == "--memory-mib") {
            if (++i == argc) throw std::invalid_argument("missing value for " + flag);
            const size_t n = number(argv[i], flag);
            if (flag == "--memory-mib") {
                if (o.command != "joulesort" || n > SIZE_MAX / (1024 * 1024))
                    throw std::invalid_argument("--memory-mib requires a valid JouleSort memory size");
                o.memory_mib = n;
            } else if (flag == "--bits") {
                if (n != 8 && n != 16 && n != 32 && n != 64)
                    throw std::invalid_argument("--bits must be 8, 16, 32, or 64");
                o.bits = static_cast<unsigned>(n);
            } else if (flag == "--threads") {
                if (n > 256) throw std::invalid_argument("--threads must be 1..256");
                o.threads = static_cast<unsigned>(n);
            } else if (flag == "--repeats") {
                if (o.command != "bench" || n > 100)
                    throw std::invalid_argument("--repeats is for bench and must be 1..100");
                o.repeats = static_cast<unsigned>(n);
            } else {
                if (o.command != "bench") throw std::invalid_argument("--count is for bench only");
                o.count = n;
            }
        } else if (flag.starts_with('-')) {
            throw std::invalid_argument("unknown option: " + flag);
        } else o.files.push_back(flag);
    }
    if (o.command != "bench" && o.files.size() != 2)
        throw std::invalid_argument(o.command + " requires INPUT and OUTPUT paths");
    if (o.command == "bench" && (!o.files.empty() || o.big_endian))
        throw std::invalid_argument("bench takes no file paths or --big-endian option");
    return o;
}

template<class T> std::vector<T> read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("cannot open input: " + path);
    const auto end = file.tellg();
    if (end < 0) throw std::runtime_error("cannot determine input size");
    const auto bytes = static_cast<uintmax_t>(end);
    if (bytes % sizeof(T)) throw std::runtime_error("input size is not a multiple of the integer width");
    if (bytes > static_cast<uintmax_t>(std::numeric_limits<std::streamsize>::max()) ||
        bytes / sizeof(T) > std::vector<T>().max_size())
        throw std::runtime_error("input is too large for memory");
    std::vector<T> values(static_cast<size_t>(bytes / sizeof(T)));
    file.seekg(0);
    if (bytes && !file.read(reinterpret_cast<char*>(values.data()), static_cast<std::streamsize>(bytes)))
        throw std::runtime_error("failed to read complete input");
    return values;
}

// Rename only after the complete output is written; input and output may be the same path.
template<class T> void write_file(const std::string& path, const std::vector<T>& values) {
    std::string temporary = path + ".tmp.XXXXXX";
    const int fd = mkstemp(temporary.data());
    if (fd < 0) throw std::runtime_error("cannot create output beside: " + path);
    FILE* file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        std::remove(temporary.c_str());
        throw std::runtime_error("cannot open temporary output");
    }
    const bool written = values.empty() ||
        std::fwrite(values.data(), sizeof(T), values.size(), file) == values.size();
    const bool closed = std::fclose(file) == 0;
    if (!written || !closed) {
        std::remove(temporary.c_str());
        throw std::runtime_error("failed to write complete output");
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error) {
        std::remove(temporary.c_str());
        throw std::runtime_error("cannot replace output: " + error.message());
    }
}

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

template<class T> void sort_file(const Options& o) {
    auto values = read_file<T>(o.files[0]);
    const bool swap = o.big_endian != (std::endian::native == std::endian::big);
    const auto start = Clock::now();
    intsort::transform(values.data(), values.size(), swap, o.signed_values, true);
    intsort::radix_sort(values.data(), values.size(), o.threads);
    intsort::transform(values.data(), values.size(), swap, o.signed_values, false);
    const double seconds = elapsed(start);
    write_file(o.files[1], values);
    std::cerr << "Sorted " << values.size() << " x " << o.bits << "-bit integers in "
              << std::fixed << std::setprecision(3) << seconds * 1000 << " ms (excluding file I/O)\n";
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    return values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2;
}

template<class T> void benchmark(const Options& o) {
    if (o.count > std::vector<T>().max_size()) throw std::length_error("--count is too large");
    std::mt19937_64 rng(42);
    std::vector<T> input(o.count);
    for (auto& value : input) value = static_cast<T>(rng());
    std::vector<double> radix_times, std_times;
    const T mask = intsort::sign_mask<T>(o.signed_values);
    auto less = [mask](T a, T b) { return T(a ^ mask) < T(b ^ mask); };
    for (unsigned repeat = 0; repeat < o.repeats; ++repeat) {
        auto actual = input, expected = input;
        const auto radix = [&] {
            const auto start = Clock::now();
            intsort::transform(actual.data(), actual.size(), false, o.signed_values, true);
            intsort::radix_sort(actual.data(), actual.size(), o.threads);
            intsort::transform(actual.data(), actual.size(), false, o.signed_values, false);
            radix_times.push_back(elapsed(start));
        };
        const auto comparison = [&] {
            const auto start = Clock::now();
            if (o.signed_values) std::sort(expected.begin(), expected.end(), less);
            else std::sort(expected.begin(), expected.end());
            std_times.push_back(elapsed(start));
        };
        if (repeat % 2) { comparison(); radix(); }
        else { radix(); comparison(); }
        if (actual != expected) throw std::runtime_error("benchmark verification failed");
    }
    const double radix = median(radix_times), comparison = median(std_times);
    std::cout << "Uniform random " << (o.signed_values ? "signed " : "unsigned ")
              << o.bits << "-bit integers, n=" << o.count
              << ", worker limit=" << (o.threads ? o.threads : intsort::default_workers())
              << ", repeats=" << o.repeats << "\n"
              << std::fixed << std::setprecision(3)
              << "radix median:    " << radix * 1000 << " ms, "
              << (o.count * sizeof(T) / 1e9) / radix << " GB/s (input bytes / time)\n"
              << "std::sort median: " << comparison * 1000 << " ms\n"
              << "speedup:          " << comparison / radix << "x\n"
              << "Verified exact equality with std::sort on every repetition.\n";
}

template<class T> void run(const Options& options) {
    if (options.command == "bench") benchmark<T>(options);
    else sort_file<T>(options);
}
} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc && std::string_view(argv[i]) != "--"; ++i) {
        if (std::string_view(argv[i]) == "--help" || std::string_view(argv[i]) == "-h") {
            usage();
            return 0;
        }
    }
    try {
        const auto o = parse(argc, argv);
        if (o.command == "joulesort") {
            const auto start = Clock::now();
            const auto count = joulesort::sort_file(o.files[0], o.files[1],
                                                   o.memory_mib * 1024 * 1024, o.threads, o.tuning);
            std::cerr << "Sorted " << count << " records in " << std::fixed
                      << std::setprecision(3) << elapsed(start) << " s (including file I/O)\n";
            return 0;
        }
        switch (o.bits) {
            case 8: run<uint8_t>(o); break;
            case 16: run<uint16_t>(o); break;
            case 32: run<uint32_t>(o); break;
            case 64: run<uint64_t>(o); break;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "intsort: " << error.what() << '\n';
        return 1;
    }
}
