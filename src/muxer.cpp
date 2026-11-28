#include "muxer.h"
#include "util.h"

extern "C" {
#include <libavutil/opt.h>
}

namespace gsr {

Muxer::~Muxer() {
    if(format_context_)
        close();
}

bool Muxer::open(const std::wstring &path, const std::string &container, const std::vector<StreamDesc> &streams, bool crash_safe) {
    const std::string path_utf8 = to_utf8(path); // FFmpeg on Windows takes UTF-8 paths
    const char *format_name = container == "mkv" ? "matroska" : "mp4";

    if(avformat_alloc_output_context2(&format_context_, nullptr, format_name, path_utf8.c_str()) < 0 || !format_context_) {
        GSR_ERROR("muxer: failed to create %s output for '%s'", format_name, path_utf8.c_str());
        format_context_ = nullptr;
        return false;
    }

    // Upstream set_format_context_options.
    if(container == "mp4") {
        av_opt_set(format_context_->priv_data, "use_editlist", "1", 0);
        if(crash_safe)
            av_opt_set(format_context_->priv_data, "movflags", "+hybrid_fragmented", 0);
    }

    for(const StreamDesc &desc : streams) {
        AVStream *stream = avformat_new_stream(format_context_, nullptr);
        if(!stream) {
            GSR_ERROR("muxer: could not allocate stream");
            avformat_free_context(format_context_);
            format_context_ = nullptr;
            return false;
        }
        stream->id = format_context_->nb_streams - 1;
        stream->time_base = desc.codec_context->time_base;
        stream->avg_frame_rate = desc.codec_context->framerate;
        avcodec_parameters_from_context(stream->codecpar, desc.codec_context);
        if(!desc.title.empty()) {
            // mkv shows "title"; mp4 stores track names as the handler name,
            // which is what Premiere / Resolve / VLC show for each audio track.
            av_dict_set(&stream->metadata, "title", desc.title.c_str(), 0);
            av_dict_set(&stream->metadata, "handler_name", desc.title.c_str(), 0);
        }
        codec_contexts_.push_back(desc.codec_context);
    }

    const int open_ret = avio_open(&format_context_->pb, path_utf8.c_str(), AVIO_FLAG_WRITE);
    if(open_ret < 0) {
        GSR_ERROR("muxer: could not open '%s': %s", path_utf8.c_str(), av_err(open_ret).c_str());
        avformat_free_context(format_context_);
        format_context_ = nullptr;
        return false;
    }

    AVDictionary *options = nullptr;
    av_dict_set(&options, "strict", "experimental", 0);
    const int header_ret = avformat_write_header(format_context_, &options);
    av_dict_free(&options);
    if(header_ret < 0) {
        GSR_ERROR("muxer: failed to write header to '%s': %s", path_utf8.c_str(), av_err(header_ret).c_str());
        avio_closep(&format_context_->pb);
        avformat_free_context(format_context_);
        format_context_ = nullptr;
        return false;
    }
    return true;
}

bool Muxer::write(const uint8_t *data, int size, int stream_index, int64_t pts, int64_t dts, int64_t duration, int flags) {
    if(!format_context_ || stream_index < 0 || stream_index >= (int)codec_contexts_.size())
        return false;

    AVPacket *packet = av_packet_alloc();
    if(!packet)
        return false;
    // Not reference counted: av_write_frame does not keep the data.
    packet->data = const_cast<uint8_t*>(data);
    packet->size = size;
    packet->stream_index = stream_index;
    packet->pts = pts;
    packet->dts = dts;
    packet->duration = duration;
    packet->flags = flags;
    av_packet_rescale_ts(packet, codec_contexts_[stream_index]->time_base, format_context_->streams[stream_index]->time_base);

    // Upstream: av_write_frame, not av_interleaved_write_frame (the latter skips/duplicates frames).
    const int ret = av_write_frame(format_context_, packet);
    packet->data = nullptr;
    av_packet_free(&packet);
    if(ret < 0) {
        if(!write_failed_logged_)
            GSR_ERROR("muxer: failed to write packet for stream %d: %s", stream_index, av_err(ret).c_str());
        write_failed_logged_ = true;
        return false;
    }
    any_written_ = true;
    return true;
}

bool Muxer::close() {
    if(!format_context_)
        return false;
    bool ok = true;
    if(any_written_) {
        const int ret = av_write_trailer(format_context_);
        if(ret < 0) {
            GSR_ERROR("muxer: failed to write trailer: %s", av_err(ret).c_str());
            ok = false;
        }
    } else {
        ok = false;
    }
    if(avio_closep(&format_context_->pb) < 0)
        ok = false;
    avformat_free_context(format_context_);
    format_context_ = nullptr;
    return ok && !write_failed_logged_;
}

} // namespace gsr
