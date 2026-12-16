#include "save.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <memory>

namespace picture {

Format formatOf(std::string_view name) noexcept {
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos) return Format::None;
    std::string end(name.substr(dot + 1));
    for (char& c : end) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    if (end == "jpg" || end == "jpeg" || end == "jpe") return Format::Jpeg;
    if (end == "png") return Format::Png;
    if (end == "webp") return Format::WebP;
    return Format::None;
}

std::string encoded(const Image& image, Format format, std::string& error) {
    if (image.empty() || format == Format::None) { error = "this kind of file can't be made here"; return {}; }
    if (std::max(image.w, image.h) > (format == Format::WebP ? 16383u : 65000u)) { error = "it's too large for this kind of file"; return {}; }
    const AVCodec* codec = format == Format::Jpeg ? avcodec_find_encoder(AV_CODEC_ID_MJPEG) : format == Format::Png ? avcodec_find_encoder(AV_CODEC_ID_PNG) : avcodec_find_encoder_by_name("libwebp");
    if (!codec) { error = "this kind of file can't be made here"; return {}; }
    struct Free {
        void operator()(AVCodecContext* c) const { avcodec_free_context(&c); }
        void operator()(AVFrame* f) const { av_frame_free(&f); }
        void operator()(AVPacket* p) const { av_packet_free(&p); }
    };
    const std::unique_ptr<AVCodecContext, Free> c(avcodec_alloc_context3(codec));
    const std::unique_ptr<AVFrame, Free> f(av_frame_alloc());
    const std::unique_ptr<AVPacket, Free> packet(av_packet_alloc());
    if (!c || !f || !packet) { error = "there isn't enough memory"; return {}; }

    bool clear = false;
    for (size_t i = 3; i < image.rgba.size() && !clear; i += 4) clear = image.rgba[i] != 255;
    std::vector<uint8_t> flat;
    const uint8_t* pixels = image.rgba.data();
    if (clear && format == Format::Jpeg) {
        flat = image.rgba;
        for (size_t i = 0; i + 3 < flat.size(); i += 4)
            for (size_t k = 0; k < 3; ++k) flat[i + k] = static_cast<uint8_t>((flat[i + k] * flat[i + 3] + 255 * (255 - flat[i + 3]) + 127) / 255);
        pixels = flat.data();
    }
    c->width = f->width = static_cast<int>(image.w);
    c->height = f->height = static_cast<int>(image.h);
    c->time_base = {1, 25};
    c->thread_count = 1;
    switch (format) {
    case Format::Jpeg:
        c->pix_fmt = AV_PIX_FMT_YUVJ444P;
        c->color_range = AVCOL_RANGE_JPEG;
        c->flags |= AV_CODEC_FLAG_QSCALE;
        c->global_quality = FF_QP2LAMBDA * 2;
        c->qmin = 1;
        f->quality = c->global_quality;
        break;
    case Format::Png: c->pix_fmt = clear ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24; break;
    default:
        c->pix_fmt = AV_PIX_FMT_BGRA;
        (void)av_opt_set(c->priv_data, "quality", "92", 0);
        break;
    }
    f->format = c->pix_fmt;
    f->color_range = c->color_range;
    if (avcodec_open2(c.get(), codec, nullptr) < 0 || av_frame_get_buffer(f.get(), 64) < 0) { error = "the file couldn't be made"; return {}; }
    SwsContext* sws = sws_getContext(f->width, f->height, AV_PIX_FMT_RGBA, f->width, f->height, c->pix_fmt, SWS_BILINEAR | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INP, nullptr, nullptr, nullptr);
    if (!sws) { error = "the file couldn't be made"; return {}; }
    if (format == Format::Jpeg) {   // (JPEG's own way to say colours, whole range)
        const int* k = sws_getCoefficients(SWS_CS_ITU601);
        (void)sws_setColorspaceDetails(sws, k, 1, k, 1, 0, 1 << 16, 1 << 16);
    }
    const uint8_t* in[4] = {pixels, nullptr, nullptr, nullptr};
    const int stride[4] = {static_cast<int>(image.w * 4), 0, 0, 0};
    const int rows = sws_scale(sws, in, stride, 0, f->height, f->data, f->linesize);
    sws_freeContext(sws);
    f->pts = 0;
    if (rows <= 0 || avcodec_send_frame(c.get(), f.get()) < 0) { error = "the file couldn't be made"; return {}; }
    (void)avcodec_send_frame(c.get(), nullptr);
    std::string out;
    while (avcodec_receive_packet(c.get(), packet.get()) == 0) {
        out.append(reinterpret_cast<const char*>(packet->data), static_cast<size_t>(packet->size));
        av_packet_unref(packet.get());
    }
    if (out.empty()) error = "the file couldn't be made";
    return out;
}

}  // namespace picture
