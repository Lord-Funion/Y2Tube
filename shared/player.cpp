#include "player.hpp"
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
#include <memory>
#include <stdexcept>

namespace tube {
namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;
// Y2Linux mt6582_hw accepts only 44.1 kHz S16_LE stereo. Convert AAC
// here instead of relying on an optional format converter in the output.
constexpr int output_rate = 44100;
constexpr int pixel_limit = 854 * 480;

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
        context->max_pixels = 896 * 512; // Allow codec block alignment.
        context->thread_count = 1;
        if (avcodec_open2(context, decoder, nullptr) < 0)
            throw std::runtime_error("Could not open the media decoder");
    }
};

struct Samples {
    AVFrame *ptr = av_frame_alloc();
    ~Samples() { av_frame_free(&ptr); }
};

struct Packet {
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
            SWS_BILINEAR, nullptr, nullptr, nullptr);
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

struct Source {
    AVFormatContext *context = nullptr;
    ~Source() { if (context) avformat_close_input(&context); }
    void open(const std::filesystem::path &path, int (*interrupt)(void *), void *state) {
        context = avformat_alloc_context();
        if (!context) throw std::runtime_error("Could not allocate a media reader");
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
    int64_t position = 0, last_picture = 0;
    bool decoded_audio = false, decoded_picture = false, paused = false, redraw = false, clock_started = false;
    Picture picture;
    Audio audio;

    Player(y2_program *p, const std::string &name, int seconds)
        : program(p), title(name), duration(seconds), deadline(Clock::now() + std::chrono::seconds(5)) {}

    void draw() {
        if (!y2_lit(program)) return;
        y2_fill(program, 0, 0, y2_width(program), y2_height(program), 0x06070A);
        if (!picture.pixels.empty())
            y2_image(program, (y2_width(program) - picture.width) / 2, (290 - picture.height) / 2,
                     picture.width, picture.height, picture.pixels.data());
        const auto short_title = title.substr(0, y2_text_fit(title.c_str(), 432, Y2_SMALL));
        y2_text_sized(program, 23, 297, short_title.c_str(), 0xF6F6F8, Y2_SMALL);
        y2_fill(program, 23, 323, 434, 4, 0x363944);
        y2_fill(program, 23, 323, static_cast<int>(434 * std::min<int64_t>(position, duration * 1000LL)
            / std::max<int64_t>(1, duration * 1000LL)), 4, 0x6EA0FF);
        const char *controls = paused ? "Play to resume     Back to stop" : "Play to pause     Back to stop";
        y2_text_sized(program, 23, 332, controls, 0xB4B8C2, Y2_SMALL);
        if (!audio.output) y2_text_sized(program, 391, 332, "Muted", 0xFFCC70, Y2_SMALL);
        y2_present(program);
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
        if (!clock_started) { start = Clock::now(); clock_started = true; }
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

    bool write_audio(int count) {
        auto progress = Clock::now();
        for (int sent = 0; sent < count;) {
            const int n = y2_sound_write(audio.output, audio.data.data() + sent * 2, count - sent);
            if (n < 0) throw std::runtime_error("Audio disconnected. Your video is still saved.");
            if (n > 0) progress = Clock::now();
            else if (Clock::now() - progress > std::chrono::seconds(3))
                throw std::runtime_error("Audio stopped responding. Your video is still saved.");
            sent += n;
            if (!event(n ? 0 : 12)) return false;
        }
        return true;
    }

    bool sound(const AVFrame &frame, int64_t pts) {
        if (!wait_until(std::max<int64_t>(0, pts - 105))) return false;
        decoded_audio = true;
        return !audio.output || write_audio(audio.convert(frame));
    }

    bool image(const AVFrame &frame, int64_t pts, Scaler &scaler) {
        if (!wait_until(pts)) return false;
        decoded_picture = true;
        last_picture = pts;
        position = pts;
        if (y2_lit(program)) {
            scaler.draw(frame, picture, 480, 276);
            draw();
        }
        return true;
    }
};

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

Playback play(y2_program *p, const std::filesystem::path &path, const std::string &title, int duration) {
    Player player(p, title, duration);
    Source input;
    input.open(path, interrupted, &player);
    const int video = input.stream(AV_CODEC_ID_H264), audio = input.stream(AV_CODEC_ID_AAC);
    if (video < 0 || audio < 0) throw std::runtime_error("Expected an H.264 video with AAC audio");
    auto *v = input.context->streams[video];
    auto *a = input.context->streams[audio];
    if (v->codecpar->height > 480 || v->codecpar->width > 854)
        throw std::runtime_error("Save this video at 480p or lower");
    Decoder picture, sound;
    picture.open(AV_CODEC_ID_H264, v->codecpar);
    sound.open(AV_CODEC_ID_AAC, a->codecpar);
    Packet packet;
    Samples frame;
    Scaler scaler;
    if (!packet.ptr || !frame.ptr) throw std::runtime_error("The player is out of memory");
    if (!player.open_audio()) return player.result;
    int64_t zero = input.context->start_time == AV_NOPTS_VALUE ? 0 : input.context->start_time / 1000;
    int64_t last_audio = 0;
    auto consume = [&](Decoder &decoder, AVStream *stream, bool visual, AVPacket *in) {
        int code = avcodec_send_packet(decoder.context, in);
        if (code < 0 && code != AVERROR_EOF) throw std::runtime_error("A media packet was damaged");
        while ((code = avcodec_receive_frame(decoder.context, frame.ptr)) >= 0) {
            const auto ts = frame.ptr->best_effort_timestamp;
            auto previous = visual ? player.last_picture : last_audio;
            auto pts = ts == AV_NOPTS_VALUE ? previous : av_rescale_q(ts, stream->time_base, {1, 1000}) - zero;
            pts = std::max<int64_t>(0, pts);
            if (pts > 21600000 || pts - previous > 8000)
                throw std::runtime_error("The video has unsupported timing");
            bool live = visual ? player.image(*frame.ptr, pts, scaler) : player.sound(*frame.ptr, pts);
            if (!visual) last_audio = pts;
            av_frame_unref(frame.ptr);
            if (!live) return false;
        }
        if (code != AVERROR(EAGAIN) && code != AVERROR_EOF)
            throw std::runtime_error("Video decoding stopped before the end");
        return true;
    };
    int result = 0;
    while (player.event(0)) {
        player.deadline = Clock::now() + std::chrono::seconds(3);
        if ((result = av_read_frame(input.context, packet.ptr)) < 0) break;
        const int index = packet.ptr->stream_index;
        bool live = index == video ? consume(picture, v, true, packet.ptr)
                  : index == audio ? consume(sound, a, false, packet.ptr) : true;
        av_packet_unref(packet.ptr);
        if (!live) return player.result;
    }
    if (player.result != Playback::complete) return player.result;
    if (result != AVERROR_EOF || (input.context->pb && input.context->pb->error))
        throw std::runtime_error("The file stopped unexpectedly");
    if (!consume(picture, v, true, nullptr) || !consume(sound, a, false, nullptr)) return player.result;
    if (!player.decoded_audio || !player.decoded_picture)
        throw std::runtime_error("Playback ended before both tracks could be decoded");
    if (player.audio.output) {
        while (int count = player.audio.render(nullptr, 0))
            if (!player.write_audio(count)) return player.result;
    }
    player.wait_until(std::max(player.last_picture, last_audio) + 230);
    // A muted fallback never counts as a full listen for automatic deletion.
    if (!player.audio.output && player.result == Playback::complete) return Playback::muted;
    return player.result;
}
}
