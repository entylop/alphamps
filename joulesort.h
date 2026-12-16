#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace joulesort {
struct Tuning {
    unsigned ranges = 0;            // Automatic first-pass fanout.
    unsigned partition_workers = 0; // Inherit the sort worker limit.
    unsigned gather_workers = 0;
    unsigned block_mib = 8;
    unsigned spill_buffer_mib = 64;
    unsigned spill_writers = 4;     // Threads that copy and flush spill buffers.
    bool reuse_leaf_buffers = true; // Keep leaf record/index arrays across leaves.
    bool prefetch_leaves = true;    // Read the next leaf while sorting this one.
    bool async_output = true;       // Write sorted blocks from a background thread.
    // Scheduling class for the I/O helper threads (spill writers, output writer,
    // range prefetch): 0 inherits, 1 utility, 2 background. On Apple silicon a
    // lower class lets macOS run them on efficiency cores. Disk I/O priority is
    // kept at the normal level either way.
    unsigned io_qos = 0;
    bool uncached_input = false;
    bool uncached_spills = false;
    bool uncached_output = false;
    bool full_sync = false;
    bool consume_input = false;     // Indy only: free input space as it is partitioned.
    // Directory for spill files. Empty means beside the output. Put it on a
    // different device from the input and output to split the I/O.
    std::string temp_dir;
    bool stats = false;
};
uint64_t sort_file(const std::string& input, const std::string& output,
                   size_t memory_bytes, unsigned workers, const Tuning& tuning = {});
}
