// Copy-only lower bound for the JouleSort spill path.
//
// Phase 1 reads the input while writing it, in fixed-size chunks, round-robin
// across N spill files (the I/O shape of the partition pass). Phase 2 rereads
// the spill files in order while appending them to one output file, then
// flushes it. Nothing is classified or sorted, so the elapsed time is the
// storage floor for a one-spill external sort with the same block sizes.
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t mib = 1024 * 1024;
constexpr size_t page = 16384;

[[noreturn]] void fail(const std::string& what) {
    throw std::system_error(errno, std::generic_category(), what);
}

void configure(int fd, bool uncached) {
#ifdef __APPLE__
    if (uncached && fcntl(fd, F_NOCACHE, 1) < 0) fail("F_NOCACHE");
#else
    (void)fd;
    if (uncached) throw std::runtime_error("--uncached requires macOS");
#endif
}

void flush(int fd) {
#ifdef __APPLE__
    if (fcntl(fd, F_FULLFSYNC) < 0) fail("F_FULLFSYNC");
#else
    if (fsync(fd) < 0) fail("fsync");
#endif
}

size_t read_some(int fd, char* data, size_t size) {
    size_t done = 0;
    while (done < size) {
        const auto n = read(fd, data + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("read");
        if (n == 0) break;
        done += n;
    }
    return done;
}

void write_all(int fd, const char* data, size_t size) {
    while (size) {
        const auto n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("write");
        data += n;
        size -= n;
    }
}

struct FreeAligned { void operator()(char* p) const { std::free(p); } };
using Buffer = std::unique_ptr<char[], FreeAligned>;
Buffer allocate(size_t size) {
    void* memory = nullptr;
    if (posix_memalign(&memory, page, size) != 0) throw std::bad_alloc();
    return Buffer(static_cast<char*>(memory));
}

double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

// Read the next block on a second thread while the current block is written.
template<class Read, class Write> double pipeline(size_t block, Read read_block, Write write_block) {
    auto current = allocate(block), next = allocate(block);
    const auto start = Clock::now();
    size_t length = read_block(current.get());
    while (length) {
        size_t following = 0;
        std::exception_ptr error;
        std::thread reader([&] {
            try { following = read_block(next.get()); }
            catch (...) { error = std::current_exception(); }
        });
        try { write_block(current.get(), length); }
        catch (...) { reader.join(); throw; }
        reader.join();
        if (error) std::rethrow_exception(error);
        std::swap(current, next);
        length = following;
    }
    return seconds(start);
}

size_t parse_size(const char* text, const char* flag) {
    char* end = nullptr;
    const auto value = std::strtoull(text, &end, 10);
    if (!*text || *end || value == 0) throw std::invalid_argument(std::string(flag) + " needs a positive integer");
    return value;
}
} // namespace

int main(int argc, char** argv) try {
    size_t files = 128, chunk_kib = 1024, block_mib = 8;
    bool uncached = false;
    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        auto value = [&] {
            if (++i == argc) throw std::invalid_argument("missing value for " + flag);
            return parse_size(argv[i], flag.c_str());
        };
        if (flag == "--files") files = value();
        else if (flag == "--chunk-kib") chunk_kib = value();
        else if (flag == "--block-mib") block_mib = value();
        else if (flag == "--uncached") uncached = true;
        else if (flag.starts_with("-")) throw std::invalid_argument("unknown option " + flag);
        else paths.push_back(flag);
    }
    if (paths.size() != 2) {
        std::cerr << "usage: roofline [--files N] [--chunk-kib N] [--block-mib N] [--uncached] INPUT SCRATCH_DIR\n";
        return 2;
    }
    const size_t chunk = chunk_kib * 1024, block = block_mib * mib;
    if (block % chunk) throw std::invalid_argument("--block-mib must be a multiple of --chunk-kib");

    const int input = open(paths[0].c_str(), O_RDONLY);
    if (input < 0) fail("open input");
    configure(input, uncached);
    std::vector<int> spills(files);
    std::vector<std::string> names(files);
    for (size_t f = 0; f < files; ++f) {
        names[f] = paths[1] + "/spill." + std::to_string(f);
        spills[f] = open(names[f].c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (spills[f] < 0) fail("create " + names[f]);
        configure(spills[f], uncached);
    }

    uint64_t bytes = 0;
    size_t cursor = 0;
    const double partition_s = pipeline(block,
        [&](char* data) { const auto n = read_some(input, data, block); bytes += n; return n; },
        [&](const char* data, size_t length) {
            for (size_t offset = 0; offset < length; offset += chunk) {
                write_all(spills[cursor], data + offset, std::min(chunk, length - offset));
                cursor = (cursor + 1) % files;
            }
        });
    close(input);
    for (int fd : spills) if (close(fd) < 0) fail("close spill");

    const auto output_name = paths[1] + "/output";
    const int output = open(output_name.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (output < 0) fail("create output");
    configure(output, uncached);
    size_t file = 0;
    int reading = -1;
    const double merge_s = pipeline(block,
        [&](char* data) -> size_t {
            while (file < files) {
                if (reading < 0) {
                    reading = open(names[file].c_str(), O_RDONLY);
                    if (reading < 0) fail("open " + names[file]);
                    configure(reading, uncached);
                    unlink(names[file].c_str()); // Space returns once the file is read, as in the sorter.
                }
                const auto n = read_some(reading, data, block);
                if (n) return n;
                close(reading);
                reading = -1;
                ++file;
            }
            return 0;
        },
        [&](const char* data, size_t length) { write_all(output, data, length); });
    const auto sync_start = Clock::now();
    flush(output);
    const double sync_s = seconds(sync_start);
    close(output);
    unlink(output_name.c_str());

    std::cerr << "roofline_bytes=" << bytes << " roofline_partition_s=" << partition_s
              << " roofline_merge_s=" << merge_s << " roofline_sync_s=" << sync_s
              << " roofline_total_s=" << partition_s + merge_s + sync_s << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << "roofline: " << error.what() << '\n';
    return 1;
}
