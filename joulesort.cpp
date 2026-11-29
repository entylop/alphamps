#include "joulesort.h"
#include "radix_sort.h"

#include <cerrno>
#include <chrono>
#include <iostream>
#include <exception>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <optional>
#include <system_error>
#include <utility>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/resource.h>

namespace joulesort {
namespace {
using Path = std::filesystem::path;
using Record = std::array<unsigned char, 100>;
using Key = std::array<unsigned char, 10>;
constexpr size_t io_records = 65536;
constexpr size_t mib = 1024 * 1024;
using Clock = std::chrono::steady_clock;
double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}
void check_space(const Path& directory, uint64_t required) {
    const auto available = std::filesystem::space(directory).available;
    if (available < required)
        throw std::runtime_error("insufficient space on " + directory.string() +
            ": need at least " + std::to_string(required) + " free bytes, have " +
            std::to_string(available));
}
size_t spill_file_limit() {
    struct rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit) != 0) return 96;
    // Leave descriptors for input, output, transient appends, and the caller.
    return limit.rlim_cur - std::min<rlim_t>(64, limit.rlim_cur / 2);
}

[[noreturn]] void io_error(const char* operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

class File {
    int fd_;
public:
    explicit File(int fd) : fd_(fd) {
        if (fd < 0) io_error("open file");
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File() { if (fd_ >= 0) close(fd_); }
    int fd() const { return fd_; }
    void configure_cache(bool uncached) const {
#ifdef __APPLE__
        if (uncached && fcntl(fd_, F_NOCACHE, 1) < 0) io_error("F_NOCACHE");
#else
        if (uncached) throw std::runtime_error("F_NOCACHE requires macOS");
#endif
    }
    void finish() {
        if (close(std::exchange(fd_, -1)) < 0) io_error("close file");
    }
    void read_records(Record* data, size_t count) const {
        auto* bytes = reinterpret_cast<unsigned char*>(data);
        size_t left = count * sizeof(Record);
        while (left) {
            const auto n = read(fd_, bytes, std::min(left, io_records * sizeof(Record)));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) io_error("read records");
            if (n == 0) throw std::runtime_error("unexpected end of input");
            bytes += n;
            left -= n;
        }
    }
    size_t write_records(const Record* data, size_t count) const {
        const auto* bytes = reinterpret_cast<const unsigned char*>(data);
        size_t left = count * sizeof(Record);
        size_t writes = 0;
        while (left) {
            const auto n = write(fd_, bytes, left);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) io_error("write records");
            if (n == 0) throw std::runtime_error("short write");
            ++writes;
            bytes += n;
            left -= n;
        }
        return writes;
    }
};

class Scratch {
    Path path_;
public:
    explicit Scratch(const Path& output) {
        auto name = (output.parent_path() / ".joulesort.XXXXXX").string();
        if (!mkdtemp(name.data())) io_error("create scratch directory beside output");
        path_ = std::move(name);
    }
    ~Scratch() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    Path operator/(const std::string& name) const { return path_ / name; }
};

struct Entry {
    uint64_t head;
    uint16_t tail;
    uint32_t index;
};
static_assert(sizeof(Entry) == 16);

Entry entry_for(const Record& record, size_t i) {
    uint64_t head;
    uint16_t tail;
    std::memcpy(&head, record.data(), sizeof(head));
    std::memcpy(&tail, record.data() + sizeof(head), sizeof(tail));
    if constexpr (std::endian::native == std::endian::little) {
        head = intsort::byte_swap(head);
        tail = intsort::byte_swap(tail);
    }
    return {head, tail, static_cast<uint32_t>(i)};
}

using Histogram = std::array<size_t, 256>;

bool entry_less(const Entry& a, const Entry& b) {
    if (a.head != b.head) return a.head < b.head;
    if (a.tail != b.tail) return a.tail < b.tail;
    return a.index < b.index;
}

void sort_entries(Entry* entries, size_t count, unsigned byte) {
    constexpr size_t comparison_cutoff = 256;
    if (count <= comparison_cutoff) {
        std::sort(entries, entries + count, entry_less);
        return;
    }
    if (byte == Key{}.size()) {
        // The in-place scatter can reorder ties. Restore their input order.
        std::sort(entries, entries + count,
                  [](const Entry& a, const Entry& b) { return a.index < b.index; });
        return;
    }

    const unsigned shift = 8 * (byte < 8 ? 7 - byte : 9 - byte);
    const auto digit = [byte, shift](const Entry& entry) -> unsigned char {
        return (byte < 8 ? entry.head : entry.tail) >> shift;
    };
    Histogram lengths{};
    for (size_t i = 0; i < count; ++i) ++lengths[digit(entries[i])];
    if (lengths[digit(entries[0])] == count) {
        sort_entries(entries, count, byte + 1);
        return;
    }

    Histogram next;
    size_t offset = 0;
    for (size_t bucket = 0; bucket < lengths.size(); ++bucket) {
        next[bucket] = offset;
        offset += lengths[bucket];
    }

    // Follow cycles into each entry's destination bucket using one temporary entry.
    size_t end = 0;
    for (size_t bucket = 0; bucket < lengths.size(); ++bucket) {
        end += lengths[bucket];
        while (next[bucket] < end) {
            const size_t start = next[bucket]++;
            Entry entry = entries[start];
            unsigned target = digit(entry);
            if (target == bucket) continue;
            do {
                std::swap(entry, entries[next[target]++]);
                target = digit(entry);
            } while (target != bucket);
            entries[start] = entry;
        }
    }

    size_t begin = 0;
    for (const size_t length : lengths) {
        if (length > 1) sort_entries(entries + begin, length, byte + 1);
        begin += length;
    }
}


class Sorter {
    const Scratch& scratch_;
    const File& output_;
    size_t leaf_records_;
    unsigned workers_;
    Tuning tuning_;
    size_t block_records_;
    uint64_t spilled_ = 0, spill_writes_ = 0, append_reopens_ = 0;
    unsigned depth_ = 0;
    double partition_s_ = 0, read_s_ = 0, sort_s_ = 0, gather_s_ = 0, write_s_ = 0;

    size_t next_part_ = 0;
    std::unique_ptr<Record[]> output_buffer_;

    void sort_leaf(File& input, size_t count, unsigned prefix) {
        if (!count) {
            input.finish();
            return;
        }
        auto start = Clock::now();
        auto records = std::make_unique_for_overwrite<Record[]>(count);
        input.read_records(records.get(), count);
        input.finish();

        read_s_ += seconds_since(start);
        start = Clock::now();
        const auto workers = std::min<size_t>(workers_, (count + io_records - 1) / io_records);
        const unsigned key_byte = prefix;
        std::vector<Histogram> cursors(workers);
        intsort::parallel_for(workers, [&](size_t worker) {
            for (size_t i = count * worker / workers; i < count * (worker + 1) / workers; ++i)
                ++cursors[worker][records[i][key_byte]];
        });
        // Assign disjoint slices to workers in input order, preserving record
        // order within a bucket before sorting the compact key/index entries.
        std::array<size_t, 257> bounds{};
        size_t offset = 0;
        for (size_t bucket = 0; bucket < 256; ++bucket) {
            bounds[bucket] = offset;
            for (auto& cursor : cursors) {
                const size_t length = cursor[bucket];
                cursor[bucket] = offset;
                offset += length;
            }
        }
        bounds.back() = offset;
        auto entries = std::make_unique_for_overwrite<Entry[]>(count);
        intsort::parallel_for(workers, [&](size_t worker) {
            auto& cursor = cursors[worker];
            for (size_t i = count * worker / workers; i < count * (worker + 1) / workers; ++i)
                entries[cursor[records[i][key_byte]]++] = entry_for(records[i], i);
        });

        std::atomic<size_t> next{0};
        intsort::parallel_for(workers, [&](size_t) {
            for (size_t bucket = next++; bucket < 256; bucket = next++) {
                const size_t begin = bounds[bucket];
                const size_t length = bounds[bucket + 1] - begin;
                if (length > 1) sort_entries(entries.get() + begin, length, key_byte + 1);
            }
        });
        sort_s_ += seconds_since(start);
        for (size_t base = 0; base < count; base += block_records_) {
            start = Clock::now();
            const auto length = std::min(block_records_, count - base);
            constexpr size_t min_gather_records = 8192;
            const auto gather_workers = std::min<size_t>(tuning_.gather_workers, (length + min_gather_records - 1) /
                                                          min_gather_records);
            intsort::parallel_for(gather_workers, [&](size_t worker) {
                for (size_t i = length * worker / gather_workers;
                     i < length * (worker + 1) / gather_workers; ++i)
                    output_buffer_[i] = records[entries[base + i].index];
            });
            gather_s_ += seconds_since(start);
            start = Clock::now();
            output_.write_records(output_buffer_.get(), length);
            write_s_ += seconds_since(start);
        }
    }

    struct Partition {
        Path path;
        std::optional<File> file;
        std::unique_ptr<Record[]> buffer;
        uint64_t count = 0;
        size_t used = 0;
        Key first{};
        unsigned common_prefix = Key{}.size();

        void observe(const Record& record, unsigned known_prefix) {
            for (unsigned b = known_prefix; b < common_prefix; ++b) {
                if (first[b] != record[b]) {
                    common_prefix = b;
                    break;
                }
            }
        }

        void flush(bool uncached, uint64_t& writes, uint64_t& reopens) {
            if (!used) return;
            if (file) {
                writes += file->write_records(buffer.get(), used);
            } else {
                File append(open(path.c_str(), O_WRONLY | O_APPEND));
                append.configure_cache(uncached);
                ++reopens;
                writes += append.write_records(buffer.get(), used);
                append.finish();
            }
            used = 0;
        }
    };

    // Quantize the printable ASCII key space uniformly while preserving the
    // lexicographic order of arbitrary binary input at both endpoints.
    static size_t range_of(const Record& r, unsigned prefix, size_t ranges, bool two_bytes) {
        if (!two_bytes) return r[prefix];
        if (r[0] < 32) return 0;
        if (r[0] > 126) return ranges - 1;
        const unsigned rank = (r[0] - 32) * 95 + std::clamp<int>(r[1], 32, 126) - 32;
        return rank * ranges / (95 * 95);
    }

    struct GroupedBlock {
        std::unique_ptr<Record[]> records;
        std::vector<size_t> ends;
        GroupedBlock(size_t count, size_t ranges)
            : records(std::make_unique_for_overwrite<Record[]>(count)), ends(ranges) {}
    };

    void split(const File& input, uint64_t count, unsigned prefix, bool two_bytes,
               std::vector<Partition>& parts) {
        const size_t ranges = parts.size();
        const size_t capacity = std::max<size_t>(1, tuning_.spill_buffer_mib * mib /
                                                    (ranges * sizeof(Record)));
        auto raw = std::make_unique_for_overwrite<Record[]>(block_records_);
        GroupedBlock current(block_records_, ranges), pending(block_records_, ranges);
        const unsigned classifiers = std::max(1u, tuning_.partition_workers - 1);
        const size_t lanes = std::min<size_t>(classifiers,
                                              (block_records_ + 8191) / 8192);
        std::vector<std::vector<size_t>> cursors(lanes, std::vector<size_t>(ranges));
        auto classify = [&](size_t length) {
            input.read_records(raw.get(), length);
            intsort::parallel_for(lanes, [&](size_t w) {
                auto& row = cursors[w];
                std::fill(row.begin(), row.end(), 0);
                for (size_t i = length * w / lanes; i < length * (w + 1) / lanes; ++i)
                    ++row[range_of(raw[i], prefix, ranges, two_bytes)];
            });
            size_t offset = 0;
            for (size_t r = 0; r < ranges; ++r) {
                for (auto& row : cursors) {
                    const auto n = row[r];
                    row[r] = offset;
                    offset += n;
                }
                current.ends[r] = offset;
            }
            intsort::parallel_for(lanes, [&](size_t w) {
                auto& row = cursors[w];
                for (size_t i = length * w / lanes; i < length * (w + 1) / lanes; ++i) {
                    const auto r = range_of(raw[i], prefix, ranges, two_bytes);
                    current.records[row[r]++] = raw[i];
                }
            });
        };

        const size_t open_spill_limit = spill_file_limit();
        size_t open_spills = 0;
        auto drain = [&] {
            for (size_t r = 0, begin = 0; r < ranges; ++r) {
                size_t i = begin;
                begin = pending.ends[r];
                if (i == begin) continue;
                auto& part = parts[r];
                if (!part.count) {
                    part.path = scratch_ / std::to_string(next_part_++);
                    part.file.emplace(open(part.path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600));
                    part.file->configure_cache(tuning_.uncached_spills);
                    if (open_spills < open_spill_limit) ++open_spills;
                    else {
                        part.file->finish();
                        part.file.reset();
                    }
                    part.buffer = std::make_unique_for_overwrite<Record[]>(capacity);
                    std::memcpy(part.first.data(), pending.records[i].data(), part.first.size());
                }
                const unsigned known = two_bytes ? prefix : prefix + 1;
                for (size_t j = i; j < begin && part.common_prefix > known; ++j)
                    part.observe(pending.records[j], known);
                part.count += begin - i;
                while (i < begin) {
                    const auto n = std::min(begin - i, capacity - part.used);
                    std::copy_n(pending.records.get() + i, n, part.buffer.get() + part.used);
                    i += n;
                    part.used += n;
                    if (part.used == capacity) part.flush(tuning_.uncached_spills, spill_writes_, append_reopens_);
                }
            }
        };

        // The writer consumes the previous block in input order while the
        // classifier prepares the next one. Never unwind through a GCD callback.
        while (count) {
            const size_t length = std::min<uint64_t>(count, block_records_);
            if (tuning_.partition_workers == 1) {
                drain();
                classify(length);
            } else {
                std::exception_ptr errors[2];
                intsort::parallel_for(2, [&](size_t stage) {
                    try {
                        if (stage == 0) classify(length);
                        else drain();
                    } catch (...) { errors[stage] = std::current_exception(); }
                });
                for (auto& error : errors) if (error) std::rethrow_exception(error);
            }
            std::swap(current, pending);
            count -= length;
        }
        drain();
        for (auto& part : parts) {
            part.flush(tuning_.uncached_spills, spill_writes_, append_reopens_);
            if (part.file) part.file->finish();
            part.file.reset();
            part.buffer.reset();
        }
    }

public:
    Sorter(const Scratch& scratch, const File& output, size_t memory_bytes, unsigned workers, const Tuning& tuning)
        : scratch_(scratch), output_(output),
          leaf_records_(std::min<size_t>(UINT32_MAX, memory_bytes / (sizeof(Record) + sizeof(Entry)))),
          workers_(workers ? workers : intsort::default_workers()),
          tuning_(tuning), block_records_(tuning.block_mib * mib / sizeof(Record)),
          output_buffer_(std::make_unique_for_overwrite<Record[]>(block_records_)) {
        if (!tuning_.partition_workers) tuning_.partition_workers = workers_;
        if (!tuning_.gather_workers) tuning_.gather_workers = workers_;
    }

    void report(double sync_s) const {
        std::cerr << "spill_bytes=" << spilled_ << " max_partition_depth=" << depth_
                  << " spill_writes=" << spill_writes_
                  << " mean_spill_write_bytes=" << (spill_writes_ ? spilled_ / spill_writes_ : 0)
                  << " spill_append_reopens=" << append_reopens_
                  << " partition_s=" << partition_s_ << " leaf_read_s=" << read_s_
                  << " leaf_sort_s=" << sort_s_ << " gather_s=" << gather_s_
                  << " output_write_s=" << write_s_ << " fsync_s=" << sync_s << '\n';
    }

    void sort(File& input, uint64_t count, unsigned prefix, unsigned depth = 0) {
        if (prefix == Key{}.size()) {
            while (count) {
                const size_t length = std::min<uint64_t>(count, block_records_);
                auto start = Clock::now();
                input.read_records(output_buffer_.get(), length);
                read_s_ += seconds_since(start);
                start = Clock::now();
                output_.write_records(output_buffer_.get(), length);
                write_s_ += seconds_since(start);
                count -= length;
            }
            input.finish();
        } else if (count <= leaf_records_) {
            sort_leaf(input, static_cast<size_t>(count), prefix);
        } else {
            if (depth) check_space(scratch_ / ".", count * sizeof(Record));
            const size_t minimum = 1 + (count - 1) / leaf_records_;
            // Leave headroom for random bucket-size variation.
            const size_t target = std::min<size_t>(4096, minimum + minimum / 4 + 1);
            const bool two_bytes = depth == 0 && (tuning_.ranges || target > 95);
            const size_t ranges = two_bytes ? (tuning_.ranges ? tuning_.ranges : target) : 256;
            std::vector<Partition> partitions(ranges);
            auto start = Clock::now();
            split(input, count, prefix, two_bytes, partitions);
            partition_s_ += seconds_since(start);
            depth_ = std::max(depth_, depth + 1);
            spilled_ += count * sizeof(Record);
            input.finish();
            for (auto& part : partitions) {
                if (!part.count) continue;
                File child(open(part.path.c_str(), O_RDONLY));
                child.configure_cache(tuning_.uncached_spills);
                // The open descriptor keeps the data until this partition is consumed.
                std::filesystem::remove(part.path);
                sort(child, part.count, part.common_prefix, depth + 1);
            }
        }
    }
};
} // namespace

uint64_t sort_file(const std::string& input_path, const std::string& output_path,
                   size_t memory_bytes, unsigned workers, const Tuning& tuning) {
    if (std::filesystem::symlink_status(output_path).type() != std::filesystem::file_type::not_found)
        throw std::runtime_error("JouleSort output already exists");
    File input(open(input_path.c_str(), O_RDONLY | O_NONBLOCK));
    input.configure_cache(tuning.uncached_input);
#ifndef __APPLE__
    if (tuning.full_sync || tuning.uncached_spills || tuning.uncached_output)
        throw std::runtime_error("requested I/O mode requires macOS");
#endif
    struct stat info{};
    if (fstat(input.fd(), &info) < 0) io_error("stat input");
    if (!S_ISREG(info.st_mode) || info.st_size < 0 || info.st_size % sizeof(Record))
        throw std::runtime_error("input must be a regular file of complete 100-byte records");
    const uint64_t count = info.st_size / sizeof(Record);
    const Scratch scratch(output_path);
    check_space(scratch / ".", info.st_size);
    const auto temporary = scratch / "output";
    File output(open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600));
    output.configure_cache(tuning.uncached_output);
    Sorter sorter(scratch, output, memory_bytes, workers, tuning);
    sorter.sort(input, count, 0);
    const auto sync_start = Clock::now();
#ifdef __APPLE__
    if (tuning.full_sync) {
        if (fcntl(output.fd(), F_FULLFSYNC) < 0) io_error("F_FULLFSYNC on sorted output");
    } else
#endif
    if (fsync(output.fd()) < 0) io_error("flush sorted output");
    const double sync_s = seconds_since(sync_start);
    output.finish();
    // Publishing with link enforces the absent-output rule even if another process races us.
    if (link(temporary.c_str(), output_path.c_str()) < 0) io_error("publish sorted output");
    if (tuning.full_sync) std::cerr << "F_FULLFSYNC succeeded\n";
    if (tuning.stats) sorter.report(sync_s);
    return count;
}
} // namespace joulesort
