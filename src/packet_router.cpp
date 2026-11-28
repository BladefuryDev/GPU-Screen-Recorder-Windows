#include "packet_router.h"
#include "util.h"

#include <algorithm>

namespace gsr {

// ---------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------

Recording::Recording(std::wstring path, std::string container, std::vector<StreamDesc> streams)
    : path_(std::move(path)), container_(std::move(container)), streams_(std::move(streams)) {}

Recording::~Recording() {
    if(thread_.joinable())
        finish();
}

bool Recording::start() {
    if(!muxer_.open(path_, container_, streams_, true))
        return false;
    thread_ = std::thread(&Recording::writer_loop, this);
    return true;
}

void Recording::offer(const PacketPtr &packet) {
    if(!started_) {
        if(packet->stream_index != kVideoStreamIndex || !(packet->flags & AV_PKT_FLAG_KEY))
            return;
        // Rescale the keyframe's time into every stream's time base, so audio and
        // video start at exactly the same moment.
        const AVRational video_tb = streams_[kVideoStreamIndex].codec_context->time_base;
        pts_offsets_.resize(streams_.size());
        for(size_t i = 0; i < streams_.size(); ++i)
            pts_offsets_[i] = av_rescale_q(packet->pts, video_tb, streams_[i].codec_context->time_base);
        started_ = true;
    }

    if(packet->stream_index < 0 || packet->stream_index >= (int)pts_offsets_.size())
        return;
    const int64_t offset = pts_offsets_[packet->stream_index];
    const int64_t pts = packet->pts - offset;
    // Audio captured before the recording's first video keyframe.
    if(pts < 0)
        return;

    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back({ packet, pts, packet->dts - offset });
    cv_.notify_one();
}

void Recording::writer_loop() {
    std::vector<uint8_t> scratch;
    std::unique_lock<std::mutex> lock(mutex_);
    for(;;) {
        cv_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
        while(!queue_.empty()) {
            Item item = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();
            const StoredPacket &p = *item.packet;
            const uint8_t *bytes = p.bytes(scratch);
            if(!bytes || !muxer_.write(bytes, (int)p.size, p.stream_index, item.pts, item.dts, p.duration, p.flags))
                write_ok_ = false;
            lock.lock();
        }
        if(stopping_)
            break;
    }
}

bool Recording::finish() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        cv_.notify_one();
    }
    if(thread_.joinable())
        thread_.join();
    const bool closed = muxer_.close();
    return closed && write_ok_ && started_;
}

// ---------------------------------------------------------------------------
// PacketRouter
// ---------------------------------------------------------------------------

void PacketRouter::init(std::vector<StreamDesc> streams) {
    streams_ = std::move(streams);
}

void PacketRouter::set_replay_seconds(double keep_seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    keep_seconds_ = keep_seconds;
    if(keep_seconds_ <= 0.0) {
        replay_.clear();
        disk_segment_.reset(); // closing the last handle deletes the file
        disk_bytes_ = 0;
    }
}

bool PacketRouter::replay_enabled() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return keep_seconds_ > 0.0;
}

// ---------------------------------------------------------------------------
// Disk replay buffer (upstream replay_buffer_disk.c)
// ---------------------------------------------------------------------------

static constexpr uint64_t kSegmentBytes = 256ull * 1024 * 1024; // upstream REPLAY_BUFFER_FILE_SIZE_BYTES

ReplaySegment::~ReplaySegment() {
    if(file_ != INVALID_HANDLE_VALUE)
        CloseHandle(file_); // delete-on-close removes the file
}

bool ReplaySegment::write(const uint8_t *data, uint32_t size, uint64_t offset) {
    std::lock_guard<std::mutex> lock(mutex_);
    OVERLAPPED ov = {};
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD written = 0;
    return WriteFile(file_, data, size, &written, &ov) && written == size;
}

bool ReplaySegment::read(uint64_t offset, uint32_t size, std::vector<uint8_t> &out) {
    std::lock_guard<std::mutex> lock(mutex_);
    out.resize(size);
    OVERLAPPED ov = {};
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD read_bytes = 0;
    return ReadFile(file_, out.data(), size, &read_bytes, &ov) && read_bytes == size;
}

const uint8_t *StoredPacket::bytes(std::vector<uint8_t> &scratch) const {
    if(!segment)
        return data.data();
    if(!segment->read(offset, size, scratch)) {
        GSR_ERROR("replay buffer: failed to read a packet back from disk");
        return nullptr;
    }
    return scratch.data();
}

void PacketRouter::set_replay_disk_folder(const std::wstring &folder) {
    std::lock_guard<std::mutex> lock(mutex_);
    disk_folder_ = folder;
    disk_segment_.reset();
    disk_bytes_ = 0;
    if(folder.empty())
        return;
    create_directories(folder);
    // Leftovers can only exist if Windows didn't get to delete them (power loss).
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((folder + L"\\Replay_*.gsrbuf").c_str(), &fd);
    if(find != INVALID_HANDLE_VALUE) {
        do { DeleteFileW((folder + L"\\" + fd.cFileName).c_str()); } while(FindNextFileW(find, &fd));
        FindClose(find);
    }
    GSR_INFO("replay buffer: on disk in %s", to_utf8(folder).c_str());
}

bool PacketRouter::write_to_disk(const uint8_t *data, uint32_t size, std::shared_ptr<ReplaySegment> *segment, uint64_t *offset) {
    if(!disk_segment_ || disk_bytes_ >= kSegmentBytes) {
        wchar_t name[64];
        swprintf(name, 64, L"\\Replay_%u_%u.gsrbuf", GetCurrentProcessId(), disk_counter_++);
        const std::wstring path = disk_folder_ + name;
        // Temporary: the OS keeps it in cache when it can. Delete-on-close: no leftovers, ever.
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if(file == INVALID_HANDLE_VALUE) {
            if(!disk_error_logged_)
                GSR_ERROR("replay buffer: can't create %s (error %lu)", to_utf8(path).c_str(), GetLastError());
            disk_error_logged_ = true;
            return false;
        }
        disk_segment_ = std::make_shared<ReplaySegment>(file, path);
        disk_bytes_ = 0;
    }
    if(!disk_segment_->write(data, size, disk_bytes_)) {
        if(!disk_error_logged_)
            GSR_ERROR("replay buffer: write failed (disk full?), error %lu", GetLastError());
        disk_error_logged_ = true;
        disk_segment_.reset(); // try a fresh file next time
        return false;
    }
    *segment = disk_segment_;
    *offset = disk_bytes_;
    disk_bytes_ += size;
    disk_error_logged_ = false;
    return true;
}

void PacketRouter::push(const AVPacket *av_packet, int stream_index, int64_t duration) {
    auto packet = std::make_shared<StoredPacket>();
    packet->data.assign(av_packet->data, av_packet->data + av_packet->size);
    packet->size = (uint32_t)av_packet->size;
    packet->pts = av_packet->pts;
    packet->dts = av_packet->dts != AV_NOPTS_VALUE ? av_packet->dts : av_packet->pts;
    packet->duration = av_packet->duration > 0 ? av_packet->duration : duration;
    packet->stream_index = stream_index;
    packet->flags = av_packet->flags;
    packet->wall_time = clock_seconds();
    PacketPtr shared = std::move(packet);

    // Free old packets outside the lock: a full minute of 4K is a lot of frees.
    std::vector<PacketPtr> dropped;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(keep_seconds_ > 0.0) {
            PacketPtr kept = shared;
            if(!disk_folder_.empty()) {
                // Disk buffer: the data goes to the segment file, the replay keeps an
                // index entry (recordings below still get the in-memory packet).
                auto entry = std::make_shared<StoredPacket>();
                entry->size = shared->size;
                entry->pts = shared->pts;
                entry->dts = shared->dts;
                entry->duration = shared->duration;
                entry->stream_index = shared->stream_index;
                entry->flags = shared->flags;
                entry->wall_time = shared->wall_time;
                kept = write_to_disk(shared->data.data(), shared->size, &entry->segment, &entry->offset) ? PacketPtr(std::move(entry)) : nullptr;
            }
            if(kept)
                replay_.push_back(kept);
            const double cutoff = shared->wall_time - keep_seconds_;
            while(!replay_.empty() && replay_.front()->wall_time < cutoff) {
                dropped.push_back(std::move(replay_.front()));
                replay_.pop_front();
            }
        }
        for(const auto &recording : recordings_)
            recording->offer(shared);
    }
}

std::vector<PacketPtr> PacketRouter::snapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::vector<PacketPtr>(replay_.begin(), replay_.end());
}

void PacketRouter::add_recording(const std::shared_ptr<Recording> &recording) {
    std::lock_guard<std::mutex> lock(mutex_);
    recordings_.push_back(recording);
}

void PacketRouter::remove_recording(const Recording *recording) {
    std::lock_guard<std::mutex> lock(mutex_);
    recordings_.erase(std::remove_if(recordings_.begin(), recordings_.end(),
        [&](const std::shared_ptr<Recording> &r) { return r.get() == recording; }), recordings_.end());
}

// ---------------------------------------------------------------------------
// Replay save (upstream replay_save_thread / gsr_replay_save_start)
// ---------------------------------------------------------------------------

bool save_replay_to_file(const std::vector<PacketPtr> &packets, double seconds, const std::wstring &path,
                         const std::string &container, const std::vector<StreamDesc> &streams, double *saved_seconds) {
    if(saved_seconds)
        *saved_seconds = 0.0;
    if(packets.empty()) {
        GSR_ERROR("replay save: the replay buffer is empty");
        return false;
    }

    // Upstream gsr_replay_buffer_find_packet_index_by_time_passed: first packet
    // newer than |seconds| ago (binary search, packets are in time order).
    size_t search_start = 0;
    if(seconds > 0.0) {
        const double cutoff = clock_seconds() - seconds;
        search_start = std::lower_bound(packets.begin(), packets.end(), cutoff,
            [](const PacketPtr &p, double t) { return p->wall_time < t; }) - packets.begin();
        if(search_start >= packets.size())
            search_start = 0;
    }

    // Upstream gsr_replay_buffer_find_keyframe.
    size_t keyframe = (size_t)-1;
    for(size_t i = search_start; i < packets.size(); ++i) {
        if(packets[i]->stream_index == kVideoStreamIndex && (packets[i]->flags & AV_PKT_FLAG_KEY)) {
            keyframe = i;
            break;
        }
    }
    if(keyframe == (size_t)-1) {
        GSR_ERROR("replay save: no video keyframe yet (saved too soon after starting?)");
        return false;
    }

    const AVRational video_tb = streams[kVideoStreamIndex].codec_context->time_base;
    const int64_t video_start = packets[keyframe]->pts;
    std::vector<int64_t> offsets(streams.size());
    for(size_t i = 0; i < streams.size(); ++i)
        offsets[i] = av_rescale_q(video_start, video_tb, streams[i].codec_context->time_base);

    Muxer muxer;
    if(!muxer.open(path, container, streams, false))
        return false;

    bool ok = true;
    int64_t last_video_pts = 0;
    std::vector<uint8_t> scratch;
    for(size_t i = keyframe; i < packets.size(); ++i) {
        const StoredPacket &p = *packets[i];
        if(p.stream_index < 0 || p.stream_index >= (int)streams.size())
            continue;
        const int64_t pts = p.pts - offsets[p.stream_index];
        if(pts < 0)
            continue;
        const uint8_t *bytes = p.bytes(scratch); // from RAM, or read back from the disk buffer
        if(!bytes || !muxer.write(bytes, (int)p.size, p.stream_index, pts, p.dts - offsets[p.stream_index], p.duration, p.flags))
            ok = false;
        if(p.stream_index == kVideoStreamIndex)
            last_video_pts = pts;
    }

    if(!muxer.close())
        ok = false;
    if(saved_seconds)
        *saved_seconds = (double)last_video_pts * av_q2d(video_tb);
    return ok;
}

} // namespace gsr
