// Output file writer. Port of upstream src/recorder/muxer.c (gsr_recording_output).
#pragma once

#include <string>
#include <vector>
#include <cstdint>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}

namespace gsr {

// One stream in the output; stream N in the file = packet stream_index N.
struct StreamDesc {
    const AVCodecContext *codec_context = nullptr;
    std::string title; // audio track name, written as metadata
};

class Muxer {
public:
    Muxer() = default;
    ~Muxer();
    Muxer(const Muxer&) = delete;
    Muxer &operator=(const Muxer&) = delete;

    // |container| "mp4" or "mkv". |crash_safe| = mp4 hybrid_fragmented: the file
    // stays playable if the program or PC dies mid-recording (upstream uses it for
    // every mp4).
    bool open(const std::wstring &path, const std::string &container, const std::vector<StreamDesc> &streams, bool crash_safe);

    // |pts|/|dts| are in the codec context's time base and already rebased so the
    // file starts at 0.
    bool write(const uint8_t *data, int size, int stream_index, int64_t pts, int64_t dts, int64_t duration, int flags);

    // Writes the trailer and closes the file. Returns false if anything failed.
    bool close();

    bool is_open() const { return format_context_ != nullptr; }

private:
    AVFormatContext *format_context_ = nullptr;
    std::vector<const AVCodecContext*> codec_contexts_;
    bool write_failed_logged_ = false;
    bool any_written_ = false;
};

} // namespace gsr
