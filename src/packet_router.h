// Where encoded packets go. Port of upstream:
//   src/encoder/encoder.c                    (packet routing, recording destinations)
//   src/replay_buffer/replay_buffer_ram.c    (replay buffer in RAM)
//   src/recorder/replay_save.c               (saving the last N seconds)
#pragma once

#include "muxer.h"
#include "util.h"

#include <memory>
#include <deque>
#include <vector>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>

namespace gsr {

constexpr int kVideoStreamIndex = 0; // audio tracks are 1..N, as upstream

// One file of the on-disk replay buffer (upstream replay_buffer_disk.c:
// gsr_replay_buffer_file). Opened delete-on-close, so Windows removes it when
// the last packet referencing it is gone, and even if the app crashes.
class ReplaySegment {
public:
    ReplaySegment(HANDLE file, std::wstring path) : file_(file), path_(std::move(path)) {}
    ~ReplaySegment();
    ReplaySegment(const ReplaySegment&) = delete;
    ReplaySegment &operator=(const ReplaySegment&) = delete;

    bool write(const uint8_t *data, uint32_t size, uint64_t offset);
    bool read(uint64_t offset, uint32_t size, std::vector<uint8_t> &out);

private:
    HANDLE file_;
    std::wstring path_;
    std::mutex mutex_;
};

// A packet copied out of FFmpeg. Upstream copies the data too: keeping AVPackets
// alive for minutes makes FFmpeg's CPU use creep up over time.
// The data is either in |data| (RAM) or at |offset| in |segment| (disk buffer).
struct StoredPacket {
    std::vector<uint8_t> data;
    std::shared_ptr<ReplaySegment> segment;
    uint64_t offset = 0;
    uint32_t size = 0;
    int64_t pts = 0, dts = 0, duration = 0; // codec time base, from the session start
    int stream_index = 0;
    int flags = 0;
    double wall_time = 0.0;                 // clock_seconds() when it was encoded

    // The packet's bytes: straight from RAM, or read from disk into |scratch|.
    const uint8_t *bytes(std::vector<uint8_t> &scratch) const;
};
using PacketPtr = std::shared_ptr<const StoredPacket>;

// ---------------------------------------------------------------------------
// Recording: one output file fed live from the encoder
// ---------------------------------------------------------------------------

class Recording {
public:
    Recording(std::wstring path, std::string container, std::vector<StreamDesc> streams);
    ~Recording();

    bool start();                       // opens the file, starts the writer thread
    void offer(const PacketPtr &packet); // called by the router for every packet
    bool finish();                      // flushes, writes the trailer, closes
    const std::wstring &path() const { return path_; }
    // True once the first video keyframe arrived (the file really started).
    bool has_started() const { return started_; }

private:
    struct Item { PacketPtr packet; int64_t pts, dts; };
    void writer_loop();

    std::wstring path_;
    std::string container_;
    std::vector<StreamDesc> streams_;
    Muxer muxer_;

    // Upstream GSR_RECORDING_FIRST_PTS_NEXT_KEYFRAME: every stream starts at the
    // first video keyframe after the recording was started.
    std::atomic<bool> started_{false};
    std::vector<int64_t> pts_offsets_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    bool stopping_ = false;
    std::thread thread_;
    bool write_ok_ = true;
};

// ---------------------------------------------------------------------------
// PacketRouter
// ---------------------------------------------------------------------------

class PacketRouter {
public:
    // |streams| in stream_index order (video first). Kept for time bases.
    void init(std::vector<StreamDesc> streams);

    // Keep this many seconds of packets for Instant Replay; 0 turns it off and
    // drops what was kept.
    void set_replay_seconds(double keep_seconds);
    bool replay_enabled() const;

    // Keep the replay buffer's data on disk in |folder| instead of RAM (only a
    // small index stays in memory). Empty folder = RAM. Call before replay starts.
    void set_replay_disk_folder(const std::wstring &folder);
    bool replay_on_disk() const { return !disk_folder_.empty(); }

    // Called by the encoder threads for every packet they receive.
    void push(const AVPacket *packet, int stream_index, int64_t duration);

    // Copy of the replay buffer (shared packets, cheap). Upstream: gsr_replay_buffer_clone.
    std::vector<PacketPtr> snapshot();

    void add_recording(const std::shared_ptr<Recording> &recording);
    void remove_recording(const Recording *recording);

    const std::vector<StreamDesc> &streams() const { return streams_; }

private:
    // Appends |data| to the current segment file, starting a new one every 256 MB.
    bool write_to_disk(const uint8_t *data, uint32_t size, std::shared_ptr<ReplaySegment> *segment, uint64_t *offset);

    std::vector<StreamDesc> streams_;
    mutable std::mutex mutex_;
    double keep_seconds_ = 0.0;
    std::deque<PacketPtr> replay_;
    std::vector<std::shared_ptr<Recording>> recordings_;

    // Disk buffer (upstream replay_buffer_disk.c)
    std::wstring disk_folder_;
    std::shared_ptr<ReplaySegment> disk_segment_;
    uint64_t disk_bytes_ = 0;
    unsigned disk_counter_ = 0;
    bool disk_error_logged_ = false;
};

// ---------------------------------------------------------------------------
// Replay save
// ---------------------------------------------------------------------------

// Writes the last |seconds| (0 = everything) of |packets| to |path|, starting on
// a video keyframe. Blocking; run it on a worker thread.
bool save_replay_to_file(const std::vector<PacketPtr> &packets, double seconds, const std::wstring &path,
                         const std::string &container, const std::vector<StreamDesc> &streams, double *saved_seconds);

} // namespace gsr
