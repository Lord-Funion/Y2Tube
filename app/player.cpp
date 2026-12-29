#include "player.hpp"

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
#include <cstring>
#include <memory>
#include <stdexcept>

namespace tube {
namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;
constexpr int rate = 48000;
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
    std::vector<int16_t> data = std::vector<int16_t>(8192 * 2);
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
                swr_alloc_set_opts2(&resample, &stereo, AV_SAMPLE_FMT_S16, rate, &channels,
                    static_cast<AVSampleFormat>(input_format), input_rate, 0, nullptr) < 0 ||
                swr_init(resample) < 0)
                throw std::runtime_error("This audio format is unavailable");
        }
        if (frame.sample_rate != input_rate || frame.ch_layout.nb_channels != input_channels ||
            frame.format != input_format || frame.nb_samples > 4096)
            throw std::runtime_error("The audio format changed during playback");
        const uint8_t *input[] = {frame.extended_data[0], input_channels == 2 ? frame.extended_data[1] : nullptr};
        auto *target = reinterpret_cast<uint8_t *>(data.data());
        int count = swr_convert(resample, &target, 8192, input, frame.nb_samples);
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
    bool decoded_picture = false, paused = false, redraw = false, clock_started = false;
    Picture picture;
    Audio audio;

    Player(y2_program *p, const std::string &name, int seconds)
        : program(p), title(name), duration(seconds), deadline(Clock::now() + std::chrono::seconds(5)) {}

    void draw() {
        if (!y2_lit(program)) return;
        y2_fill(program, 0, 0, y2_width(program), y2_height(program), 0x101216);
        if (!picture.pixels.empty())
            y2_image(program, (y2_width(program) - picture.width) / 2, (290 - picture.height) / 2,
                     picture.width, picture.height, picture.pixels.data());
        const auto short_title = title.substr(0, y2_text_fit(title.c_str(), 432, Y2_SMALL));
        y2_text_sized(program, 23, 297, short_title.c_str(), 0xEDF1F7, Y2_SMALL);
        y2_fill(program, 23, 323, 434, 4, 0x363944);
        y2_fill(program, 23, 323, static_cast<int>(434 * std::min<int64_t>(position, duration * 1000LL)
            / std::max<int64_t>(1, duration * 1000LL)), 4, 0xFF6876);
        y2_text_sized(program, 23, 332, paused ? "Play to resume     Back to stop" :
            "Play to pause     Back to stop", 0xABB4C6, Y2_SMALL);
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

    bool sound(const AVFrame &frame, int64_t pts) {
        if (!wait_until(std::max<int64_t>(0, pts - 105))) return false;
        if (!audio.output) audio.output = y2_sound_open(program, rate, 2);
        if (!audio.output) throw std::runtime_error("Audio is unavailable. Check the output");
        const int count = audio.convert(frame);
        for (int sent = 0; sent < count;) {
            const int n = y2_sound_write(audio.output, audio.data.data() + sent * 2, count - sent);
            if (n < 0) throw std::runtime_error("The audio output was disconnected");
            sent += n;
            if (!event(n ? 0 : 12)) return false;
        }
        return true;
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
    if (!player.audio.output || !player.decoded_picture)
        throw std::runtime_error("Playback ended before both tracks could be decoded");
    player.wait_until(std::max(player.last_picture, last_audio) + 230);
    return player.result;
}
}
