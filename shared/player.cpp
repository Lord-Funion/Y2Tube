#include "player.hpp"
#include "brand.hpp"
#ifdef Y2TUBE_SD
#include "card.hpp"
#include <fcntl.h>
#include <unistd.h>
#endif
#include "y2ui.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <deque>
#include <memory>
#include <stdexcept>

namespace tube {
namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;
// Y2Linux mt6582_hw accepts only 44.1 kHz S16_LE stereo. Convert AAC
// here instead of relying on an optional format converter in the output.
constexpr int output_rate = 44100;
#ifdef Y2TUBE_SD
constexpr int max_video_width = 1920, max_video_height = 1080;
#else
constexpr int max_video_width = 854, max_video_height = 480;
#endif
constexpr int pixel_limit = max_video_width * max_video_height;

struct Decoder {
    AVCodecContext *context = nullptr;
    ~Decoder() { if (context) avcodec_free_context(&context); }

    void open(AVCodecID id, const AVCodecParameters *parameters) {
        const auto *decoder = avcodec_find_decoder(id);
        if (!decoder) throw std::runtime_error("This video codec is unavailable");
        context = avcodec_alloc_context3(decoder);
        if (!context) throw std::runtime_error("Could not allocate a decoder");
        if (parameters && avcodec_parameters_to_context(context, parameters) < 0)
            throw std::runtime_error("The video track is invalid");
        context->max_pixels = ((max_video_width + 63) / 64 * 64) * ((max_video_height + 63) / 64 * 64);
        // Decode consecutive H.264 pictures on two of the Y2's four cores.
        context->thread_count = id == AV_CODEC_ID_H264 ? 2 : 1;
        if (avcodec_open2(context, decoder, nullptr) < 0)
            throw std::runtime_error("Could not open the media decoder");
    }
};

struct Samples {
    AVFrame *ptr = av_frame_alloc();
    ~Samples() { av_frame_free(&ptr); }
};

struct Packet {
    Packet() = default;
    Packet(const Packet &) = delete;
    Packet &operator=(const Packet &) = delete;
    AVPacket *ptr = av_packet_alloc();
    ~Packet() { av_packet_free(&ptr); }
};

struct Scaler {
    SwsContext *context = nullptr;
    ~Scaler() { sws_free_context(&context); }

    void draw(const AVFrame &frame, Picture &out, int max_width, int max_height) {
        if (frame.width < 1 || frame.height < 1 || int64_t(frame.width) * frame.height > pixel_limit)
            throw std::runtime_error("Video resolution is too high");
        const int width = std::min(max_width, std::max(1, max_height * frame.width / frame.height));
        const int height = std::min(max_height, std::max(1, width * frame.height / frame.width));
        context = sws_getCachedContext(context, frame.width, frame.height,
            static_cast<AVPixelFormat>(frame.format), width, height, AV_PIX_FMT_BGRA,
            frame.format == AV_PIX_FMT_YUV420P ? SWS_FAST_BILINEAR : SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!context) throw std::runtime_error("Could not resize the video");
        out.width = width;
        out.height = height;
        out.pixels.resize(static_cast<size_t>(width) * height);
        uint8_t *planes[] = {reinterpret_cast<uint8_t *>(out.pixels.data()), nullptr, nullptr, nullptr};
        int pitch[] = {width * 4, 0, 0, 0};
        if (sws_scale(context, frame.data, frame.linesize, 0, frame.height, planes, pitch) != height)
            throw std::runtime_error("Could not draw the video frame");
    }
};

#ifdef Y2TUBE_SD
// Present a FAT32 set of segments to the demuxer as one seekable MP4.
// Keep file descriptors open so a card swap cannot join two different videos.
struct Segments {
    AVIOContext *io = nullptr;
    int descriptors[16]{};
    size_t count = 0;
    int64_t position = 0, bytes = 0, stride = 0;
    ~Segments() {
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
        while (count) close(descriptors[--count]);
    }
    static int read_packet(void *opaque, uint8_t *data, int length) {
        auto &s = *static_cast<Segments *>(opaque);
        if (s.position == s.bytes) return AVERROR_EOF;
        auto index = static_cast<size_t>(s.position / s.stride);
        if (index >= s.count) return AVERROR(EIO);
        auto n = pread(s.descriptors[index], data, length, s.position % s.stride);
        if (n <= 0) return AVERROR(EIO);
        s.position += n;
        return static_cast<int>(n);
    }
    static int64_t seek(void *opaque, int64_t offset, int whence) {
        auto &s = *static_cast<Segments *>(opaque);
        whence &= ~AVSEEK_FORCE;
        if (whence == AVSEEK_SIZE) return s.bytes;
        auto base = whence == SEEK_SET ? int64_t(0) : whence == SEEK_CUR ? s.position :
                    whence == SEEK_END ? s.bytes : int64_t(-1);
        if (base < 0 || offset < -base || offset > s.bytes - base) return AVERROR(EINVAL);
        return s.position = base + offset;
    }
    void open_parts(const fs::path &path) {
        bytes = static_cast<int64_t>(card::size(path));
        stride = static_cast<int64_t>(fs::file_size(path / "0"));
        if (bytes <= 0 || bytes > static_cast<int64_t>(file_limit) || stride <= 0)
            throw std::runtime_error("Invalid video size");
        for (int64_t at = 0; at < bytes; at += stride) {
            if (count >= 16) throw std::runtime_error("Invalid video segment count");
            auto file = path / std::to_string(count);
            int fd = ::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0) throw std::runtime_error("Cannot read SD card video");
            descriptors[count++] = fd;
            if (lseek(fd, 0, SEEK_END) != std::min(stride, bytes - at))
                throw std::runtime_error("Incomplete SD card video");
        }
        constexpr int length = 65536;
        auto *buf = static_cast<uint8_t *>(av_malloc(length));
        if (!buf) throw std::bad_alloc();
        io = avio_alloc_context(buf, length, 0, this, read_packet, nullptr, seek);
        if (!io) { av_free(buf); throw std::bad_alloc(); }
    }
};
#endif

struct Source {
#ifdef Y2TUBE_SD
    Segments parts;
#endif
    AVFormatContext *context = nullptr;
    ~Source() { if (context) avformat_close_input(&context); }
    void open(const std::filesystem::path &path, int (*interrupt)(void *), void *state) {
#ifdef Y2TUBE_SD
        if (path.extension() == ".parts") parts.open_parts(path);
#endif
        context = avformat_alloc_context();
        if (!context) throw std::runtime_error("Could not allocate a media reader");
#ifdef Y2TUBE_SD
        if (parts.io) {
            context->pb = parts.io;
            context->flags |= AVFMT_FLAG_CUSTOM_IO;
        }
#endif
        context->interrupt_callback = {interrupt, state};
        AVDictionary *options = nullptr;
        av_dict_set(&options, "protocol_whitelist", "file", 0);
        av_dict_set(&options, "max_streams", "8", 0);
        av_dict_set(&options, "probesize", "1048576", 0);
        av_dict_set(&options, "analyzeduration", "1500000", 0);
        const auto *mp4 = av_find_input_format("mov");
        int result = -1;
        if (mp4) result = avformat_open_input(&context, path.c_str(), mp4, &options);
        else { avformat_free_context(context); context = nullptr; }
        av_dict_free(&options);
        if (result < 0 || avformat_find_stream_info(context, nullptr) < 0)
            throw std::runtime_error("Could not read this MP4");
    }
    int stream(AVCodecID id) const {
        for (unsigned i = 0; i < context->nb_streams; ++i)
            if (context->streams[i]->codecpar->codec_id == id &&
                !(context->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC))
                return static_cast<int>(i);
        return -1;
    }
};

struct Audio {
    SwrContext *resample = nullptr;
    y2_sound *output = nullptr;
    std::vector<int16_t> data;
    int input_rate = 0, input_channels = 0, input_format = -1;
    ~Audio() {
        if (output) y2_sound_close(output);
        if (resample) swr_free(&resample);
    }

    int convert(const AVFrame &frame) {
        if (!resample) {
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            AVChannelLayout channels = frame.ch_layout;
            input_rate = frame.sample_rate;
            input_channels = channels.nb_channels;
            input_format = frame.format;
            if (input_rate < 8000 || input_rate > 96000 || input_channels < 1 || input_channels > 2 ||
                swr_alloc_set_opts2(&resample, &stereo, AV_SAMPLE_FMT_S16, output_rate, &channels,
                    static_cast<AVSampleFormat>(input_format), input_rate, 0, nullptr) < 0 ||
                swr_init(resample) < 0)
                throw std::runtime_error("This audio format is unavailable");
        }
        if (frame.sample_rate != input_rate || frame.ch_layout.nb_channels != input_channels ||
            frame.format != input_format || frame.nb_samples > 4096)
            throw std::runtime_error("The audio format changed during playback");
        const uint8_t *input[] = {frame.extended_data[0], input_channels == 2 ? frame.extended_data[1] : nullptr};
        return render(input, frame.nb_samples);
    }

    int render(const uint8_t **input, int samples) {
        const int frames = swr_get_out_samples(resample, samples);
        if (frames < 0 || frames > 32768) throw std::runtime_error("Unexpected audio buffer size");
        if (!frames) return 0;
        data.resize(static_cast<size_t>(frames) * 2);
        auto *target = reinterpret_cast<uint8_t *>(data.data());
        int count = swr_convert(resample, &target, frames, input, samples);
        if (count < 0) throw std::runtime_error("Could not convert the video's audio");
        return count;
    }
};

struct Player {
    y2_program *program;
    const std::string &title;
    int duration;
    Playback result = Playback::complete;
    Clock::time_point start = Clock::now(), deadline;
    Playhead &progress;
    int64_t next_checkpoint;
    int shown_width = -1, shown_height = -1;
    bool shown_pause = false;
    bool paused = false, redraw = false, clock_started = false;
    Picture picture;
    Audio audio;

    Player(y2_program *p, const std::string &name, int seconds, Playhead &mark)
        : program(p), title(name), duration(seconds), deadline(Clock::now() + std::chrono::seconds(5)),
          progress(mark), next_checkpoint(mark.start_ms + 10000) {}

    void draw(bool new_picture = false) {
        if (!y2_lit(program)) return;
        int w = y2_width(program), h = y2_height(program);
        if (picture.width > w || picture.height > h) throw std::runtime_error("Display is too small");
        // The SDK retains pixels across page flips. Only the progress bar and
        // the opaque video rectangle change from one running frame to the next.
        const bool repaint = redraw || shown_pause != paused || shown_width != picture.width ||
                             shown_height != picture.height;
        if (repaint) {
            shown_width = picture.width;
            shown_height = picture.height;
            shown_pause = paused;
            y2_fill(program, 0, 0, w, h, 0x06070A);
            const auto short_title = title.substr(0, y2_text_fit(title.c_str(), 432, Y2_SMALL));
            y2_text_sized(program, 23, 297, short_title.c_str(), 0xF6F6F8, Y2_SMALL);
            const char *controls = paused ? "Play to resume     Back to stop" : "Play to pause     Back to stop";
            y2_text_sized(program, 23, 332, controls, 0xB4B8C2, Y2_SMALL);
            if (!audio.output) y2_text_sized(program, 391, 332, "Muted", 0xFFCC70, Y2_SMALL);
        }
        if ((repaint || new_picture) && !picture.pixels.empty()) {
            int x = (w - picture.width) / 2, y = (std::min(290, h) - picture.height) / 2;
            auto *dest = y2_pixels(program) + y * w + x;
            if (picture.width == w) {
                std::memcpy(dest, picture.pixels.data(), picture.pixels.size() * sizeof(uint32_t));
            } else {
                for (int row = 0; row < picture.height; ++row)
                    std::memcpy(dest + row * w, picture.pixels.data() + row * picture.width,
                                picture.width * sizeof(uint32_t));
            }
        }
        y2_fill(program, 23, 323, 434, 4, 0x363944);
        y2_fill(program, 23, 323, static_cast<int>(434 * std::clamp<int64_t>(progress.position, 0, duration * 1000LL)
            / std::max<int64_t>(1, duration * 1000LL)), 4, 0x6EA0FF);
        if (y2_present(program) < 0) throw std::runtime_error("Display stopped. Your video is still saved.");
    }

    bool event(int ms) {
        auto e = y2_wait(program, ms);
        if (e.kind == Y2_END) result = Playback::end;
        if (e.kind == Y2_RELEASED && e.button == Y2_BACK) result = Playback::stopped;
        if (e.kind == Y2_REDRAW) redraw = true;
        if (e.kind == Y2_PRESSED && e.button == Y2_PLAY && clock_started) {
            auto then = Clock::now();
            paused = true;
            draw();
            progress.checkpoint(progress.position);
            while (result == Playback::complete) {
                auto next = y2_wait(program, -1);
                if (next.kind == Y2_END) result = Playback::end;
                if (next.kind == Y2_RELEASED && next.button == Y2_BACK) result = Playback::stopped;
                if (next.kind == Y2_REDRAW) draw();
                if (next.kind == Y2_PRESSED && next.button == Y2_PLAY) break;
            }
            start += Clock::now() - then;
            paused = false;
            redraw = true;
        }
        if (redraw && result == Playback::complete) { draw(); redraw = false; }
        return result == Playback::complete;
    }

    bool wait_until(int64_t ms) {
        if (!clock_started) { start = Clock::now() - Ms(progress.start_ms); clock_started = true; }
        while (result == Playback::complete) {
            auto left = std::chrono::duration_cast<Ms>(start + Ms(ms) - Clock::now()).count();
            if (left <= 0) return event(0);
            if (!event(static_cast<int>(std::min<int64_t>(left, 35)))) return false;
        }
        return false;
    }

    // Resolve the output before starting the picture clock. Never reopen a
    // disconnected headphone stream on the speaker during playback.
    bool open_audio() {
        while (result == Playback::complete) {
            int why = 0;
            for (int attempt = 0; attempt < 3; ++attempt) {
                errno = 0;
                audio.output = y2_sound_open(program, output_rate, 2);
                if (audio.output) return true;
                why = errno;
                if (attempt == 2 || (why != EBUSY && why != EAGAIN && why != EINTR && why != ENODEV)) break;
                const auto until = Clock::now() + Ms(180 * (attempt + 1));
                while (Clock::now() < until) if (!event(25)) return false;
            }
            const char *reason = "Audio unavailable";
            if (why == EBUSY || why == EAGAIN) reason = "Audio in use";
            if (why == EACCES || why == EPERM) reason = "Audio permission denied";
            if (why == ENODEV || why == ENOENT) reason = "No audio device";
            if (why == EINVAL) reason = "Audio format refused";
            if (why == ENOSYS) reason = "Audio library missing";
            const auto title = std::string(reason) + (why ? " (" + std::to_string(why) + ")" : "");
            const y2_item choices[] = {{"Retry audio", nullptr}, {"Play muted", "Keep video"}, {"Go back", nullptr}};
            int choice = y2_menu(program, title.c_str(), choices, 3, 0);
            if (choice == 0) continue;
            if (choice == 1) return true;
            result = choice == Y2_MUST_END ? Playback::end : Playback::stopped;
        }
        return false;
    }

    bool write_audio(int count, int skip = 0) {
        auto last_write = Clock::now();
        for (int sent = skip; sent < count;) {
            const int n = y2_sound_write(audio.output, audio.data.data() + sent * 2, count - sent);
            if (n < 0) throw std::runtime_error("Audio disconnected. Your video is still saved.");
            if (n > 0) last_write = Clock::now();
            else if (Clock::now() - last_write > std::chrono::seconds(3))
                throw std::runtime_error("Audio stopped responding. Your video is still saved.");
            sent += n;
            if (!event(n ? 0 : 4)) return false;
        }
        return true;
    }

    int64_t elapsed() const {
        return std::chrono::duration_cast<Ms>(Clock::now() - start).count();
    }

    bool image(const AVFrame &frame, int64_t pts, Scaler &scaler) {
        // Never spend another display refresh on an obsolete picture. Its
        // reference frames were still decoded, so the next picture is valid.
        if (!picture.pixels.empty() && elapsed() - pts > 42) return event(0);
        if (y2_lit(program)) scaler.draw(frame, picture, 480, 276);
        if (!wait_until(pts)) return false;
        progress.position = pts;
        if (y2_lit(program)) draw(true);
        if (pts >= next_checkpoint) {
            progress.checkpoint(pts);
            next_checkpoint = pts + 10000;
        }
        return true;
    }
};

// One MP4 chunk can hold half a second or more of just one track.
// Keep the other track compressed while finding the next frame we need.
struct Track {
    AVStream *stream;
    Decoder decoder;
    Samples frame;
    std::deque<Packet> packets;
    size_t bytes = 0;
    int64_t pts = 0;
    bool ready = false, ended = false, first = true;

    explicit Track(AVStream *s) : stream(s) {
        if (!frame.ptr) throw std::runtime_error("Could not allocate a playback frame");
        decoder.open(s->codecpar->codec_id, s->codecpar);
    }

    void queue(AVPacket *packet) {
        if (packet->size < 0 || packets.size() >= 1024 || bytes + packet->size > 4 * 1024 * 1024)
            throw std::runtime_error("Audio and video are too far apart in this file");
        packets.emplace_back();
        if (!packets.back().ptr) throw std::runtime_error("Not enough memory to buffer video");
        bytes += packet->size;
        av_packet_move_ref(packets.back().ptr, packet);
    }

    void feed() {
        AVPacket *packet = packets.empty() ? nullptr : packets.front().ptr;
        int code = avcodec_send_packet(decoder.context, packet);
        if (code < 0 && code != AVERROR_EOF) throw std::runtime_error("A media packet was damaged");
        if (packet) {
            bytes -= packet->size;
            packets.pop_front();
        }
    }

    bool receive(int64_t zero) {
        int code = avcodec_receive_frame(decoder.context, frame.ptr);
        if (code == AVERROR(EAGAIN)) return false;
        if (code == AVERROR_EOF) { ended = true; return true; }
        if (code < 0) throw std::runtime_error("Video decoding stopped before the end");
        auto stamp = frame.ptr->best_effort_timestamp;
        auto time = stamp == AV_NOPTS_VALUE ? pts : av_rescale_q(stamp, stream->time_base, {1, 1000}) - zero;
        if (time < -60000 || time > 21600000 || (!first && time - pts > 8000))
            throw std::runtime_error("The video has unsupported timing");
        first = false;
        pts = std::max<int64_t>(0, time);
        ready = true;
        return true;
    }
};

struct Reader {
    AVFormatContext *input;
    Player &player;
    int64_t zero;
    Packet packet;
    bool eof = false;

    Reader(AVFormatContext *c, Player &owner) : input(c), player(owner),
        zero(c->start_time == AV_NOPTS_VALUE ? 0 : c->start_time / 1000) {
        if (!packet.ptr) throw std::runtime_error("Could not allocate a media packet");
    }

    bool next(Track &wanted, Track &other) {
        if (wanted.ready || wanted.ended) return true;
        while (!wanted.receive(zero)) {
            while (wanted.packets.empty() && !eof) {
                if (!player.event(0)) return false;
                player.deadline = Clock::now() + std::chrono::seconds(3);
                int code = av_read_frame(input, packet.ptr);
                if (code < 0) {
                    if (code != AVERROR_EOF || (input->pb && input->pb->error))
                        throw std::runtime_error("The file stopped unexpectedly");
                    eof = true;
                    break;
                }
                if (packet.ptr->flags & AV_PKT_FLAG_CORRUPT) throw std::runtime_error("Incomplete media packet");
                if (packet.ptr->stream_index == wanted.stream->index) wanted.queue(packet.ptr);
                else if (packet.ptr->stream_index == other.stream->index) other.queue(packet.ptr);
                av_packet_unref(packet.ptr);
            }
            wanted.feed();
        }
        return true;
    }
};

// Seeking jumps to an earlier keyframe. Decode its references without
// displaying them, advancing both tracks so long GOPs do not fill either queue.
bool preroll(Reader &reader, Track &picture, Track &sound, int64_t target) {
    for (;;) {
        if (!reader.next(picture, sound) || !reader.next(sound, picture)) return false;
        if (!picture.ready || !sound.ready)
            throw std::runtime_error("Cannot resume this video. Choose Start over.");
        const auto &frame = *sound.frame.ptr;
        if (frame.sample_rate < 8000 || frame.nb_samples <= 0 || frame.nb_samples > 4096)
            throw std::runtime_error("Invalid audio frame");
        bool before = sound.pts + int64_t(frame.nb_samples) * 1000 / frame.sample_rate <= target;
        if (!before && picture.pts >= target) {
            if (picture.pts - target > 8000 || sound.pts - target > 8000)
                throw std::runtime_error("Unsupported video timing. Try Start over.");
            return true;
        }
        if (before && (picture.pts >= target || sound.pts <= picture.pts)) sound.ready = false;
        else picture.ready = false;
    }
}

int interrupted(void *opaque) {
    auto &p = *static_cast<Player *>(opaque);
    if (p.result != Playback::complete) return 1;
    return Clock::now() >= p.deadline;
}
}

Picture preview(const std::string &jpeg) {
    if (jpeg.size() < 3 || static_cast<unsigned char>(jpeg[0]) != 0xFF ||
        static_cast<unsigned char>(jpeg[1]) != 0xD8) return {};
    Decoder decoder;
    decoder.open(AV_CODEC_ID_MJPEG, nullptr);
    Packet packet;
    Samples frame;
    if (!packet.ptr || !frame.ptr || av_new_packet(packet.ptr, static_cast<int>(jpeg.size())) < 0) return {};
    memcpy(packet.ptr->data, jpeg.data(), jpeg.size());
    if (avcodec_send_packet(decoder.context, packet.ptr) < 0 ||
        avcodec_receive_frame(decoder.context, frame.ptr) < 0) return {};
    Scaler scale;
    Picture output;
    scale.draw(*frame.ptr, output, 192, 108);
    return output;
}

// Fragmented conversions can end cleanly at a fragment boundary without delivering
// the whole movie. Check the actual packets in both tracks against the source runtime.
int inspect_mp4(const std::filesystem::path &path, int seconds, const std::function<bool()> &keep_going) {
    Source input;
    input.open(path, nullptr, nullptr);
    const int video = input.stream(AV_CODEC_ID_H264), audio = input.stream(AV_CODEC_ID_AAC);
    if (video < 0 || audio < 0) throw std::runtime_error("Expected H.264 video and AAC sound.");
    const auto *v = input.context->streams[video]->codecpar;
    const auto *a = input.context->streams[audio]->codecpar;
    if (v->width < 1 || v->width > 854 || v->height < 1 || v->height > 480 ||
        a->ch_layout.nb_channels < 1 || a->ch_layout.nb_channels > 2 ||
        a->sample_rate < 8000 || a->sample_rate > 96000)
        throw std::runtime_error("Choose a stereo MP4 up to 854 x 480.");
    int64_t last[2] = {}, first[2] = {INT64_MAX, INT64_MAX};
    Packet packet;
    if (!packet.ptr) throw std::runtime_error("Could not allocate a media packet.");
    int result, count = 0;
    while ((result = av_read_frame(input.context, packet.ptr)) == 0) {
        const auto &pkt = *packet.ptr;
        if (pkt.flags & AV_PKT_FLAG_CORRUPT) throw std::runtime_error("Incomplete media packet.");
        if (pkt.stream_index == video || pkt.stream_index == audio) {
            auto pos = pkt.pts == AV_NOPTS_VALUE ? pkt.dts : pkt.pts;
            auto base = input.context->streams[pkt.stream_index]->time_base;
            int track = pkt.stream_index == video ? 0 : 1;
            if (pos != AV_NOPTS_VALUE) {
                int64_t start = av_rescale_q(pos, base, {1, 1000});
                int64_t len = av_rescale_q(pkt.duration, base, {1, 1000});
                if (start < -60000 || start > 21660000 || len < 0 || len > 21600000)
                    throw std::runtime_error("Invalid video timestamps.");
                first[track] = std::min(first[track], start);
                last[track] = std::max(last[track], start + len);
            }
        }
        av_packet_unref(packet.ptr);
        if (++count % 256 == 0 && !keep_going()) throw std::runtime_error("Cancelled");
    }
    if (result != AVERROR_EOF || (input.context->pb && input.context->pb->error))
        throw std::runtime_error("Could not read the complete file.");
    for (int i : {0, 1}) {
        auto span = last[i] - first[i];
        if (first[i] == INT64_MAX || span < seconds * 1000 - std::min(2000, seconds * 200) ||
            span > seconds * 1000 + 5000)
            throw std::runtime_error("Download did not match the video duration.");
    }
    return v->height;
}

Playback play(y2_program *p, const std::filesystem::path &path, const std::string &title, int duration, Playhead &progress) {
    Player player(p, title, duration, progress);
    Source input;
    input.open(path, interrupted, &player);
    const int video = input.stream(AV_CODEC_ID_H264), audio = input.stream(AV_CODEC_ID_AAC);
    if (video < 0 || audio < 0) throw std::runtime_error("Expected an H.264 video with AAC audio");
    auto *v = input.context->streams[video];
    auto *a = input.context->streams[audio];
    if (v->codecpar->height > max_video_height || v->codecpar->width > max_video_width)
        throw std::runtime_error("Video exceeds the supported dimensions");
    const auto target = progress.start_ms;
    if (target > 0) {
        int64_t origin = input.context->start_time == AV_NOPTS_VALUE ? 0 : input.context->start_time / 1000;
        auto seek = av_rescale_q(origin + target, {1, 1000}, v->time_base);
        if (av_seek_frame(input.context, video, seek, AVSEEK_FLAG_BACKWARD) < 0)
            throw std::runtime_error("Cannot seek in this video. Choose Start over.");
    }
    Track picture(v), sound(a);
    Reader reader(input.context, player);
    Scaler scaler;
    if (!preroll(reader, picture, sound, target)) return player.result;
    if (!player.open_audio()) return player.result;

    // Schedule by presentation time, never by the order of chunks in the file.
    // Reserve space for one 46 ms HE-AAC block in the SDK's 200 ms sound buffer.
    constexpr int audio_lead = 150;
    while (picture.ready || sound.ready) {
        if (!player.event(0)) return player.result;
        int64_t due = std::max<int64_t>(target, sound.pts - audio_lead);
        if (sound.ready && (!picture.ready || due <= picture.pts)) {
            if (!player.wait_until(due)) return player.result;
            if (player.audio.output) {
                const int count = player.audio.convert(*sound.frame.ptr);
                const int skip = static_cast<int>(std::min<int64_t>(count,
                    std::max<int64_t>(0, target - sound.pts) * output_rate / 1000));
                if (!player.write_audio(count, skip)) return player.result;
            }
            sound.ready = false;
            if (!reader.next(sound, picture)) return player.result;
        } else {
            if (!player.image(*picture.frame.ptr, picture.pts, scaler)) return player.result;
            picture.ready = false;
            if (!reader.next(picture, sound)) return player.result;
        }
    }
    if (player.audio.output) {
        while (int count = player.audio.render(nullptr, 0))
            if (!player.write_audio(count)) return player.result;
    }
    player.wait_until(std::max(picture.pts, sound.pts) + 230);
    // A muted fallback never counts as a full listen for automatic deletion.
    if (!player.audio.output && player.result == Playback::complete) return Playback::muted;
    return player.result;
}
}
