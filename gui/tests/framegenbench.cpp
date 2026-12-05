// Scores generated midpoints against real footage: chiaki-frame-generation-bench stream.y4m truth.y4m [crops]
// stream.y4m holds the even frames of a clip as the client receives them (encoded, then decoded);
// truth.y4m holds the odd frames in between, uncompressed.
#include "cadence.h"
#include "vulkanframes.h"
#ifdef CHIAKI_RIFE
#include "rifeframes.h"
#endif
#include <QCoreApplication>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {
struct Y4m {
    FILE* file = nullptr;
    int width = 0, height = 0;
    explicit Y4m(const char* path)
    {
        file = fopen(path, "rb");
        char header[256] {};
        if (!file || !fgets(header, sizeof header, file))
            return;
        for (char* token = strtok(header, " \n"); token; token = strtok(nullptr, " \n")) {
            if (token[0] == 'W') width = atoi(token + 1);
            if (token[0] == 'H') height = atoi(token + 1);
        }
    }
    ~Y4m() { if (file) fclose(file); }
    VideoFrameRef next()
    {
        char marker[64];
        if (!fgets(marker, sizeof marker, file) || strncmp(marker, "FRAME", 5))
            return {};
        auto image = ownVideoFrame(av_frame_alloc());
        image->format = AV_PIX_FMT_NV12;
        image->width = width;
        image->height = height;
        av_frame_get_buffer(image.get(), 64);
        std::vector<uint8_t> u(size_t(width / 2) * (height / 2)), v(u.size());
        for (int y = 0; y < height; ++y)
            fread(image->data[0] + y * image->linesize[0], 1, width, file);
        fread(u.data(), 1, u.size(), file);
        fread(v.data(), 1, v.size(), file);
        for (int y = 0; y < height / 2; ++y) {
            uint8_t* row = image->data[1] + y * image->linesize[1];
            for (int x = 0; x < width / 2; ++x) {
                row[2 * x] = u[size_t(y) * (width / 2) + x];
                row[2 * x + 1] = v[size_t(y) * (width / 2) + x];
            }
        }
        return image;
    }
};

// Luma in 8-bit levels; a P010 sample made from an 8-bit one rounds back to it exactly.
int luma(const AVFrame* f, int x, int y)
{
    const uint8_t* row = f->data[0] + y * f->linesize[0];
    if (f->format == AV_PIX_FMT_P010LE)
        return (reinterpret_cast<const uint16_t*>(row)[x] + 128) >> 8;
    return row[x];
}

double lumaPsnr(const AVFrame* a, const AVFrame* b)
{
    double squared = 0;
    const int margin = 32;
    long count = 0;
    for (int y = margin; y < a->height - margin; ++y)
        for (int x = margin; x < a->width - margin; ++x, ++count) {
            const int d = luma(a, x, y) - luma(b, x, y);
            squared += d * d;
        }
    return 10 * std::log10(255.0 * 255.0 / std::max(squared / count, 1e-9));
}

// A static overlay with sharp edges, like HUD text, drawn identically on every frame.
constexpr int hudX = 96, hudY = 96, hudW = 240, hudH = 64;
void stampHud(AVFrame* f)
{
    for (int y = hudY; y < hudY + hudH; ++y)
        for (int x = hudX; x < hudX + hudW; ++x)
            f->data[0][y * f->linesize[0] + x] = (x / 5 + y / 7) % 3 ? 235 : 16;
    for (int y = hudY / 2; y < (hudY + hudH) / 2; ++y)
        for (int x = hudX / 2; x < (hudX + hudW) / 2; ++x) {
            f->data[1][y * f->linesize[1] + 2 * x] = 90;
            f->data[1][y * f->linesize[1] + 2 * x + 1] = 200;
        }
}

// Overlay samples away from its edge, where the 3x3 stillness test can see the moving scene.
long hudChanges(const AVFrame* generated, const AVFrame* source)
{
    long changed = 0;
    for (int plane = 0; plane < 2; ++plane) {
        const int sub = plane ? 2 : 1, inset = plane ? 2 : 1, bytes = generated->format == AV_PIX_FMT_P010LE ? 2 : 1;
        for (int y = hudY / sub + inset; y < (hudY + hudH) / sub - inset; ++y)
            changed += std::memcmp(generated->data[plane] + y * generated->linesize[plane] + (hudX + inset * sub) * bytes,
                source->data[plane] + y * source->linesize[plane] + (hudX + inset * sub) * bytes,
                size_t(hudW - 2 * inset * sub) * bytes) != 0;
    }
    return changed;
}

// The same picture as 10-bit P010, optionally tagged as a BT.2020 PQ stream.
VideoFrameRef deepen(const VideoFrameRef& source, bool pq)
{
    auto image = ownVideoFrame(av_frame_alloc());
    image->format = AV_PIX_FMT_P010LE;
    image->width = source->width;
    image->height = source->height;
    av_frame_get_buffer(image.get(), 64);
    for (int plane = 0; plane < 2; ++plane)
        for (int y = 0; y < source->height >> plane; ++y) {
            auto* out = reinterpret_cast<uint16_t*>(image->data[plane] + y * image->linesize[plane]);
            const uint8_t* in = source->data[plane] + y * source->linesize[plane];
            for (int x = 0; x < source->width; ++x)
                out[x] = uint16_t(in[x] << 8);
        }
    image->color_range = AVCOL_RANGE_MPEG;
    if (pq) {
        image->colorspace = AVCOL_SPC_BT2020_NCL;
        image->color_primaries = AVCOL_PRI_BT2020;
        image->color_trc = AVCOL_TRC_SMPTE2084;
    }
    return image;
}

void saveCrop(const AVFrame* image, const std::string& path, int x0, int y0, int size)
{
    FILE* out = fopen(path.c_str(), "wb");
    fprintf(out, "P5 %d %d 255\n", size, size);
    for (int y = y0; y < y0 + size; ++y)
        fwrite(image->data[0] + y * image->linesize[0] + x0, 1, size, out);
    fclose(out);
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    auto arguments = app.arguments();
    const bool useNeural = arguments.removeAll(QStringLiteral("--rife")) > 0;
    const bool timingOnly = arguments.removeAll(QStringLiteral("--90")) > 0;
    const bool profile = arguments.removeAll(QStringLiteral("--profile")) > 0;
    const bool pq = arguments.removeAll(QStringLiteral("--pq")) > 0;
    const bool tenBit = arguments.removeAll(QStringLiteral("--p010")) > 0 || pq;
    const bool hud = arguments.removeAll(QStringLiteral("--hud")) > 0;
    // Hold RIFE to the deadlines of a 30 fps game in the RIFE build, as a live stream does.
    const bool budgeted = arguments.removeAll(QStringLiteral("--budget")) > 0;
    std::map<std::string, int> used;
    long hudChanged = 0;
    if (arguments.size() < 3 || (timingOnly && !useNeural) || !VulkanFrames::supported()) {
        fprintf(stderr, "usage: %s stream.y4m truth.y4m [crop-prefix] [--rife [--90] [--profile]] [--p010 | --pq] [--hud] [--budget]\n", argv[0]);
        return 2;
    }
    Y4m stream(arguments[1].toLocal8Bit().constData()), truth(arguments[2].toLocal8Bit().constData());
    VulkanFrames engine(useNeural);
#ifdef CHIAKI_RIFE
    // The engine's first model, which it always uses without a frame budget.
    const auto rife = useNeural ? RifeFrames::shared("rife-v4.15") : nullptr;
    if (profile && rife)
        rife->setProfiling(true);
#endif
    const int steps = timingOnly ? 3 : 2;
    const int methods = useNeural ? 1 : 3;
    const char* names[] = { useNeural ? "RIFE" : "Local motion", "Camera pan", "Frame blend" };
    double total[4] {}, worst[4] { 99, 99, 99, 99 }, milliseconds[3] {};
    int pairs = 0;
    const auto read = [&](Y4m& clip) {
        auto image = clip.next();
        if (image && hud)
            stampHud(image.get());
        return image && tenBit ? deepen(image, pq) : image;
    };
    if (budgeted) {
        // The app compiles its kernels on small blank frames before a stream starts.
        auto blank = ownVideoFrame(av_frame_alloc());
        blank->format = tenBit ? AV_PIX_FMT_P010LE : AV_PIX_FMT_NV12;
        blank->width = 128;
        blank->height = 72;
        av_frame_get_buffer(blank.get(), 64);
        for (int i = 0; i < 2; ++i)
            memset(blank->data[i], 0, size_t(blank->linesize[i]) * (i ? 36 : 72));
        for (int i = 0; i < 2; ++i)
            engine.interpolate(blank, blank, steps, FrameGenerationMethod::Motion);
    }
    VideoFrameRef previous = read(stream), predicted;
    // Low lag predicts the frame after the newer source frame, so it is scored against the next pair's middle.
    double predictTotal = 0, predictWorst = 99, predictMs = 0;
    int predictPairs = 0;
    long predictHudChanged = 0;
    for (VideoFrameRef current = read(stream), middle = read(truth); current && middle;
         previous = current, current = read(stream), middle = read(truth), ++pairs) {
        const double repeat = lumaPsnr(previous.get(), middle.get());
        total[3] += repeat;
        worst[3] = std::min(worst[3], repeat);
        if (predicted && !timingOnly) {
            const double score = lumaPsnr(predicted.get(), middle.get());
            predictTotal += score;
            predictWorst = std::min(predictWorst, score);
            ++predictPairs;
        }
        for (int m = 0; m < methods; ++m) {
            const auto start = std::chrono::steady_clock::now();
            auto generated = engine.interpolate(previous, current, steps, FrameGenerationMethod(m),
                budgeted ? frameBudget(1 / 30.0, steps, .045) : 0);
            if (m == 0 && engine.interpolator())
                ++used[engine.interpolator()];
            if (!useNeural || pairs >= 4)
                milliseconds[m] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (generated.empty()) {
                fprintf(stderr, "%s produced no frame\n", names[m]);
                return 1;
            }
            if (useNeural && !budgeted && m == 0 && (!engine.interpolator() || std::strncmp(engine.interpolator(), "RIFE", 4))) {
                fprintf(stderr, "RIFE was unavailable on this run\n");
                return 1;
            }
            if (hud && m == 0)
                for (const auto& image : generated)
                    hudChanged += hudChanges(image.get(), previous.get());
            if (timingOnly)
                continue;
            const double score = lumaPsnr(generated[0].get(), middle.get());
            total[m] += score;
            worst[m] = std::min(worst[m], score);
            if (arguments.size() > 3 && pairs % 8 == 4)
                saveCrop(generated[0].get(), arguments[3].toStdString() + "-" + std::to_string(pairs) + "-m" + std::to_string(m) + ".pgm",
                    middle->width / 2 - 192, middle->height / 2 - 192, 384);
        }
        if (!useNeural) {
            const auto start = std::chrono::steady_clock::now();
            auto ahead = engine.interpolate(previous, current, steps, FrameGenerationMethod::Predict);
            predictMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (ahead.empty()) {
                fprintf(stderr, "Low lag produced no frame\n");
                return 1;
            }
            if (hud)
                for (const auto& image : ahead)
                    predictHudChanged += hudChanges(image.get(), current.get());
            predicted = ahead[0];
        }
        if (arguments.size() > 3 && pairs % 8 == 4)
            saveCrop(middle.get(), arguments[3].toStdString() + "-" + std::to_string(pairs) + "-truth.pgm",
                middle->width / 2 - 192, middle->height / 2 - 192, 384);
    }
    if (useNeural) {
        if (pairs <= 4)
            return 1;
        printf("RIFE: %.2f ms/pair for %d generated frame(s) including upload and readback\n",
            milliseconds[0] / (pairs - 4), steps - 1);
#ifdef CHIAKI_RIFE
        if (profile && rife) {
            const auto t = rife->timing();
            printf("RIFE per pair: upload %.2f ms, inference %.2f ms, readback %.2f ms (each stage waited)\n",
                t.upload / t.pairs, t.inference / t.pairs, t.readback / t.pairs);
        }
#endif
        if (!timingOnly)
            printf("%d pairs; mean %.2f dB, worst %.2f dB\n", pairs, total[0] / pairs, worst[0]);
        if (hud)
            printf("HUD rows changed: %ld\n", hudChanged);
        for (const auto& [name, count] : used)
            printf("%s: %d pairs\n", name.c_str(), count);
        fflush(stdout);
        return 0;
    }
    printf("%d pairs\n", pairs);
    for (int m = 0; m < 4; ++m)
        printf("%-13s mean %.2f dB  worst %.2f dB%s\n", m < 3 ? names[m] : "Repeat", total[m] / pairs, worst[m],
            m < 3 ? (" " + std::to_string(milliseconds[m] / pairs).substr(0, 5) + " ms/pair incl. upload").c_str() : "");
    printf("%-13s mean %.2f dB  worst %.2f dB %.2f ms/pair incl. upload, against the frame after the newer one\n", "Low lag",
        predictTotal / std::max(predictPairs, 1), predictWorst, predictMs / std::max(pairs, 1));
    if (hud)
        printf("HUD rows changed: Local motion %ld, Low lag %ld\n", hudChanged, predictHudChanged);
    return 0;
}
