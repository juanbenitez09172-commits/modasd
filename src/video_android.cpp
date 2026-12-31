// Android: decodifica el MP4 en bucle con MediaCodec (NDK).
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include "video.hpp"

struct VideoPlayer::State {
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::vector<uint8_t> frame;
    int width = 0;
    int height = 0;
    bool fresh = false;
    std::string error;
};

namespace {
    using StatePtr = std::shared_ptr<VideoPlayer::State>;

    void fail(StatePtr const& state, std::string const& text) {
        std::lock_guard lock(state->mutex);
        state->error = "video: " + text;
    }

    // Todo lo que hay que liberar, en el orden correcto.
    struct Decoder {
        int fd = -1;
        AMediaExtractor* extractor = nullptr;
        AMediaFormat* format = nullptr;
        AImageReader* reader = nullptr;
        AMediaCodec* codec = nullptr;
        bool started = false;

        ~Decoder() {
            if (started) AMediaCodec_stop(codec);
            if (codec) AMediaCodec_delete(codec);
            if (reader) AImageReader_delete(reader);
            if (format) AMediaFormat_delete(format);
            if (extractor) AMediaExtractor_delete(extractor);
            if (fd >= 0) close(fd);
        }
    };

    // Pasa una imagen YUV 4:2:0 a RGBA, achicada a lo ancho.
    bool convert(AImage* image, std::vector<uint8_t>& out, int& outW, int& outH) {
        AImageCropRect crop{};
        if (AImage_getCropRect(image, &crop) != AMEDIA_OK) return false;
        int srcW = crop.right - crop.left;
        int srcH = crop.bottom - crop.top;
        if (srcW <= 0 || srcH <= 0) return false;

        uint8_t* planes[3] = {};
        int rowStride[3] = {};
        int pixelStride[3] = {};
        for (int i = 0; i < 3; i++) {
            int length = 0;
            if (AImage_getPlaneData(image, i, &planes[i], &length) != AMEDIA_OK) return false;
            if (AImage_getPlaneRowStride(image, i, &rowStride[i]) != AMEDIA_OK) return false;
            if (AImage_getPlanePixelStride(image, i, &pixelStride[i]) != AMEDIA_OK) return false;
        }

        outW = std::min(srcW, 384);
        outH = std::max(1, srcH * outW / srcW);
        out.resize(static_cast<size_t>(outW) * outH * 4);
        auto clamp = [](int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); };

        for (int y = 0; y < outH; y++) {
            int sy = crop.top + y * srcH / outH;
            uint8_t const* yRow = planes[0] + static_cast<size_t>(sy) * rowStride[0];
            uint8_t const* uRow = planes[1] + static_cast<size_t>(sy / 2) * rowStride[1];
            uint8_t const* vRow = planes[2] + static_cast<size_t>(sy / 2) * rowStride[2];
            uint8_t* dst = out.data() + static_cast<size_t>(y) * outW * 4;
            for (int x = 0; x < outW; x++) {
                int sx = crop.left + x * srcW / outW;
                int c = 298 * (yRow[sx * pixelStride[0]] - 16) + 128;
                int d = uRow[(sx / 2) * pixelStride[1]] - 128;
                int e = vRow[(sx / 2) * pixelStride[2]] - 128;
                dst[x * 4 + 0] = clamp((c + 409 * e) >> 8);
                dst[x * 4 + 1] = clamp((c - 100 * d - 208 * e) >> 8);
                dst[x * 4 + 2] = clamp((c + 516 * d) >> 8);
                dst[x * 4 + 3] = 255;
            }
        }
        return true;
    }

    void decodeLoop(StatePtr state, std::filesystem::path file) {
        Decoder dec;
        dec.fd = open(file.string().c_str(), O_RDONLY);
        struct stat info{};
        if (dec.fd < 0 || fstat(dec.fd, &info) != 0) return fail(state, "no se pudo abrir");

        dec.extractor = AMediaExtractor_new();
        if (AMediaExtractor_setDataSourceFd(dec.extractor, dec.fd, 0, info.st_size) != AMEDIA_OK) {
            return fail(state, "archivo no valido");
        }

        std::string mime;
        size_t tracks = AMediaExtractor_getTrackCount(dec.extractor);
        for (size_t i = 0; i < tracks; i++) {
            auto format = AMediaExtractor_getTrackFormat(dec.extractor, i);
            char const* type = nullptr;
            if (AMediaFormat_getString(format, AMEDIAFORMAT_KEY_MIME, &type)
                && type && std::strncmp(type, "video/", 6) == 0) {
                mime = type;
                dec.format = format;
                AMediaExtractor_selectTrack(dec.extractor, i);
                break;
            }
            AMediaFormat_delete(format);
        }
        if (!dec.format) return fail(state, "sin pista de video");

        int32_t width = 0, height = 0;
        if (!AMediaFormat_getInt32(dec.format, AMEDIAFORMAT_KEY_WIDTH, &width)
            || !AMediaFormat_getInt32(dec.format, AMEDIAFORMAT_KEY_HEIGHT, &height)) {
            return fail(state, "sin tamano");
        }
        if (AImageReader_new(width, height, AIMAGE_FORMAT_YUV_420_888, 4, &dec.reader) != AMEDIA_OK) {
            return fail(state, "lector");
        }
        ANativeWindow* window = nullptr;
        if (AImageReader_getWindow(dec.reader, &window) != AMEDIA_OK) return fail(state, "ventana");

        dec.codec = AMediaCodec_createDecoderByType(mime.c_str());
        if (!dec.codec) return fail(state, "sin decodificador");
        if (AMediaCodec_configure(dec.codec, dec.format, window, nullptr, 0) != AMEDIA_OK) {
            return fail(state, "configurar");
        }
        if (AMediaCodec_start(dec.codec) != AMEDIA_OK) return fail(state, "iniciar");
        dec.started = true;

        auto start = std::chrono::steady_clock::now();
        bool inputDone = false;
        int framesThisLoop = 0;
        std::vector<uint8_t> pixels;

        while (!state->stop) {
            if (!inputDone) {
                ssize_t in = AMediaCodec_dequeueInputBuffer(dec.codec, 5000);
                if (in >= 0) {
                    size_t capacity = 0;
                    uint8_t* buffer = AMediaCodec_getInputBuffer(dec.codec, in, &capacity);
                    ssize_t size = buffer ? AMediaExtractor_readSampleData(dec.extractor, buffer, capacity) : -1;
                    if (size < 0) {
                        AMediaCodec_queueInputBuffer(dec.codec, in, 0, 0, 0,
                            AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                        inputDone = true;
                    }
                    else {
                        AMediaCodec_queueInputBuffer(dec.codec, in, 0, size,
                            AMediaExtractor_getSampleTime(dec.extractor), 0);
                        AMediaExtractor_advance(dec.extractor);
                    }
                }
            }

            AMediaCodecBufferInfo output{};
            ssize_t out = AMediaCodec_dequeueOutputBuffer(dec.codec, &output, 5000);
            if (out < 0) continue;

            bool end = output.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
            bool render = output.size > 0;
            if (render) {
                auto due = start + std::chrono::microseconds(output.presentationTimeUs);
                while (!state->stop && std::chrono::steady_clock::now() < due) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
            }
            AMediaCodec_releaseOutputBuffer(dec.codec, out, render);

            if (render) {
                AImage* image = nullptr;
                // La imagen llega un instante despues de soltar el buffer.
                for (int i = 0; i < 20 && !image && !state->stop; i++) {
                    if (AImageReader_acquireLatestImage(dec.reader, &image) != AMEDIA_OK) {
                        image = nullptr;
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                }
                if (image) {
                    int w = 0, h = 0;
                    bool ok = convert(image, pixels, w, h);
                    AImage_delete(image);
                    if (!ok) return fail(state, "formato de imagen");
                    framesThisLoop++;
                    std::lock_guard lock(state->mutex);
                    state->frame.swap(pixels);
                    state->width = w;
                    state->height = h;
                    state->fresh = true;
                }
            }

            if (end) {
                if (framesThisLoop == 0) return fail(state, "sin cuadros");
                framesThisLoop = 0;
                inputDone = false;
                AMediaExtractor_seekTo(dec.extractor, 0, AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC);
                AMediaCodec_flush(dec.codec);
                start = std::chrono::steady_clock::now();
            }
        }
    }
}

VideoPlayer::VideoPlayer(std::filesystem::path const& file) : m_state(std::make_shared<State>()) {
    std::thread(decodeLoop, m_state, file).detach();
}

VideoPlayer::~VideoPlayer() {
    m_state->stop = true;
}

std::string VideoPlayer::error() {
    std::lock_guard lock(m_state->mutex);
    return m_state->error;
}

bool VideoPlayer::takeFrame(std::vector<uint8_t>& out, int& width, int& height) {
    std::lock_guard lock(m_state->mutex);
    if (!m_state->fresh) return false;
    out = m_state->frame;
    width = m_state->width;
    height = m_state->height;
    m_state->fresh = false;
    return true;
}
