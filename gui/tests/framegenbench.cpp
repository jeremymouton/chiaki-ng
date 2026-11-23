// Scores generated midpoints against real footage: chiaki-frame-generation-bench stream.y4m truth.y4m [crops]
// stream.y4m holds the even frames of a clip as the client receives them (encoded, then decoded);
// truth.y4m holds the odd frames in between, uncompressed.
#include "vulkanframes.h"
#include <QCoreApplication>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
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

double lumaPsnr(const AVFrame* a, const AVFrame* b)
{
    double squared = 0;
    const int margin = 32;
    long count = 0;
    for (int y = margin; y < a->height - margin; ++y) {
        const uint8_t* p = a->data[0] + y * a->linesize[0];
        const uint8_t* q = b->data[0] + y * b->linesize[0];
        for (int x = margin; x < a->width - margin; ++x, ++count) {
            const int d = int(p[x]) - q[x];
            squared += d * d;
        }
    }
    return 10 * std::log10(255.0 * 255.0 / std::max(squared / count, 1e-9));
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
    if (arguments.size() < 3 || (timingOnly && !useNeural) || !VulkanFrames::supported()) {
        fprintf(stderr, "usage: %s stream.y4m truth.y4m [crop-prefix] [--rife [--90]]\n", argv[0]);
        return 2;
    }
    Y4m stream(arguments[1].toLocal8Bit().constData()), truth(arguments[2].toLocal8Bit().constData());
    VulkanFrames engine(useNeural);
    const int steps = timingOnly ? 3 : 2;
    const int methods = useNeural ? 1 : 3;
    const char* names[] = { useNeural ? "RIFE" : "Local motion", "Camera pan", "Frame blend" };
    double total[4] {}, worst[4] { 99, 99, 99, 99 }, milliseconds[3] {};
    int pairs = 0;
    VideoFrameRef previous = stream.next();
    for (VideoFrameRef current = stream.next(), middle = truth.next(); current && middle;
         previous = current, current = stream.next(), middle = truth.next(), ++pairs) {
        const double repeat = lumaPsnr(previous.get(), middle.get());
        total[3] += repeat;
        worst[3] = std::min(worst[3], repeat);
        for (int m = 0; m < methods; ++m) {
            const auto start = std::chrono::steady_clock::now();
            auto generated = engine.interpolate(previous, current, steps, FrameGenerationMethod(m));
            if (!useNeural || pairs >= 4)
                milliseconds[m] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (generated.empty()) {
                fprintf(stderr, "%s produced no frame\n", names[m]);
                return 1;
            }
            if (useNeural && m == 0 && (!engine.interpolator() || std::strcmp(engine.interpolator(), "RIFE"))) {
                fprintf(stderr, "RIFE was unavailable on this run\n");
                return 1;
            }
            if (timingOnly)
                continue;
            const double score = lumaPsnr(generated[0].get(), middle.get());
            total[m] += score;
            worst[m] = std::min(worst[m], score);
            if (arguments.size() > 3 && pairs % 8 == 4)
                saveCrop(generated[0].get(), arguments[3].toStdString() + "-" + std::to_string(pairs) + "-m" + std::to_string(m) + ".pgm",
                    middle->width / 2 - 192, middle->height / 2 - 192, 384);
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
        if (!timingOnly)
            printf("%d pairs; mean %.2f dB, worst %.2f dB\n", pairs, total[0] / pairs, worst[0]);
        fflush(stdout);
        return 0;
    }
    printf("%d pairs\n", pairs);
    for (int m = 0; m < 4; ++m)
        printf("%-13s mean %.2f dB  worst %.2f dB%s\n", m < 3 ? names[m] : "Repeat", total[m] / pairs, worst[m],
            m < 3 ? (" " + std::to_string(milliseconds[m] / pairs).substr(0, 5) + " ms/pair incl. upload").c_str() : "");
    return 0;
}
