// oc-spaghetti - PrintGuard model runner (NCNN) for the Creator 5.
// SPDX-License-Identifier: AGPL-3.0-only
//
// Preprocessing follows the PrintGuard model metadata (models/*/metadata.json):
// square tile -> resize the shortest edge (Pillow-style bilinear with antialias,
// uint8 rounding after each pass) -> centre crop -> RGB -> ImageNet mean/std.
// A wide region of interest is split into overlapping squares (at least 20 %
// overlap, at most 4:1 coverage) and the frame takes the highest tile score,
// as PrintGuard does.
#include "net.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"

#include "detect.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>

namespace {

struct Model {
    ncnn::Net net;
    int light = 0, size = 224, resized = 256;
};

Model *g_model = nullptr;

double ms_now()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* One output column/row of the resampling filter: first source index + fixed-point weights. */
struct Tap {
    int start;
    std::vector<int> w;
};

const int PREC = 22;

/* Pillow BILINEAR (triangle) filter with antialias, only for the outputs kept after
   the centre crop: source length `side` -> `resized`, keep `cropped` from the middle. */
std::vector<Tap> make_taps(int side, int resized, int cropped)
{
    const double scale = (double)side / resized;
    const double support = scale > 1.0 ? scale : 1.0;
    const int off = (resized - cropped) / 2;
    std::vector<Tap> taps(cropped);
    for (int i = 0; i < cropped; i++) {
        const double centre = (i + off + 0.5) * scale;
        int a = (int)(centre - support + 0.5), b = (int)(centre + support + 0.5);
        if (a < 0) a = 0;
        if (b > side) b = side;
        std::vector<double> c;
        double sum = 0;
        for (int j = a; j < b; j++) {
            double x = fabs((j - centre + 0.5) / support);
            double v = x < 1.0 ? 1.0 - x : 0.0;
            c.push_back(v);
            sum += v;
        }
        taps[i].start = a;
        for (double v : c) taps[i].w.push_back((int)(v / (sum > 0 ? sum : 1) * (1 << PREC) + 0.5));
    }
    return taps;
}

inline unsigned char clamp8(int v)
{
    v >>= PREC;
    return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* tile (tx,ty,side x side) of an RGB image `width` wide -> normalised NCHW tensor in `in` */
void preprocess(const unsigned char *rgb, int width, int tx, int ty, int side, int resized, ncnn::Mat &in)
{
    static const float mean[3] = {0.485f, 0.456f, 0.406f}, stdv[3] = {0.229f, 0.224f, 0.225f};
    const int out = in.w;
    const std::vector<Tap> taps = make_taps(side, resized, out);
    std::vector<unsigned char> h((size_t)side * out * 3);

    for (int y = 0; y < side; y++) {                       /* horizontal pass */
        const unsigned char *row = rgb + ((size_t)(ty + y) * width + tx) * 3;
        unsigned char *dst = &h[(size_t)y * out * 3];
        for (int x = 0; x < out; x++) {
            const Tap &t = taps[x];
            int r = 1 << (PREC - 1), g = r, b = r;
            const unsigned char *p = row + (size_t)t.start * 3;
            for (size_t k = 0; k < t.w.size(); k++, p += 3) {
                r += p[0] * t.w[k];
                g += p[1] * t.w[k];
                b += p[2] * t.w[k];
            }
            dst[x * 3] = clamp8(r);
            dst[x * 3 + 1] = clamp8(g);
            dst[x * 3 + 2] = clamp8(b);
        }
    }
    for (int c = 0; c < 3; c++) {                          /* vertical pass + normalise */
        ncnn::Mat plane = in.channel(c);
        const float k1 = 1.f / (255.f * stdv[c]), k0 = mean[c] / stdv[c];
        for (int y = 0; y < out; y++) {
            const Tap &t = taps[y];
            float *dst = plane.row(y);
            for (int x = 0; x < out; x++) {
                int s = 1 << (PREC - 1);
                const unsigned char *p = &h[((size_t)t.start * out + x) * 3 + c];
                for (size_t k = 0; k < t.w.size(); k++, p += (size_t)out * 3) s += *p * t.w[k];
                dst[x] = clamp8(s) * k1 - k0;
            }
        }
    }
}

/* Perspective map of the unit square onto a quadrilateral (Heckbert):
   q = tl,tr,br,bl in pixels; (u,v) in [0,1] -> (x,y). */
struct Quad {
    double a, b, c, d, e, f, g, h;
    explicit Quad(const double *q)
    {
        double x0 = q[0], y0 = q[1], x1 = q[2], y1 = q[3], x2 = q[4], y2 = q[5], x3 = q[6], y3 = q[7];
        double sx = x0 - x1 + x2 - x3, sy = y0 - y1 + y2 - y3;
        if (fabs(sx) < 1e-9 && fabs(sy) < 1e-9) {          /* parallelogram */
            a = x1 - x0; b = x2 - x1; c = x0; d = y1 - y0; e = y2 - y1; f = y0; g = h = 0;
        } else {
            double dx1 = x1 - x2, dx2 = x3 - x2, dy1 = y1 - y2, dy2 = y3 - y2;
            double den = dx1 * dy2 - dx2 * dy1;
            if (fabs(den) < 1e-9) den = 1e-9;
            g = (sx * dy2 - dx2 * sy) / den;
            h = (dx1 * sy - sx * dy1) / den;
            a = x1 - x0 + g * x1; b = x3 - x0 + h * x3; c = x0;
            d = y1 - y0 + g * y1; e = y3 - y0 + h * y3; f = y0;
        }
    }
    void map(double u, double v, double *x, double *y) const
    {
        double w = g * u + h * v + 1.0;
        *x = (a * u + b * v + c) / w;
        *y = (d * u + e * v + f) / w;
    }
};

double dist(double ax, double ay, double bx, double by) { return hypot(ax - bx, ay - by); }

/* bilinear sample of the quad into a W x H RGB image */
void warp(const unsigned char *rgb, int width, int height, const Quad &Q, int W, int H, unsigned char *out)
{
    for (int y = 0; y < H; y++) {
        double v = (y + 0.5) / H;
        for (int x = 0; x < W; x++) {
            double sx, sy;
            Q.map((x + 0.5) / W, v, &sx, &sy);
            sx -= 0.5;
            sy -= 0.5;
            if (sx < 0) sx = 0;
            if (sy < 0) sy = 0;
            if (sx > width - 1.001) sx = width - 1.001;
            if (sy > height - 1.001) sy = height - 1.001;
            int ix = (int)sx, iy = (int)sy;
            int fx = (int)((sx - ix) * 256), fy = (int)((sy - iy) * 256);
            const unsigned char *p = rgb + ((size_t)iy * width + ix) * 3, *pn = p + (size_t)width * 3;
            unsigned char *o = out + ((size_t)y * W + x) * 3;
            for (int c = 0; c < 3; c++) {
                int top = p[c] * (256 - fx) + p[c + 3] * fx, bot = pn[c] * (256 - fx) + pn[c + 3] * fx;
                o[c] = (unsigned char)((top * (256 - fy) + bot * fy + 32768) >> 16);
            }
        }
    }
}

}  // namespace

extern "C" {

int det_load(const char *models_dir, int light)
{
    char param[600], bin[600];
    if (g_model && g_model->light == light) return 0;
    det_unload();
    snprintf(param, sizeof(param), "%s/%s.param", models_dir, light ? "light" : "standard");
    snprintf(bin, sizeof(bin), "%s/%s.bin", models_dir, light ? "light" : "standard");
    Model *m = new Model;
    m->light = light;
    m->size = light ? 256 : 224;
    m->resized = light ? 293 : 256;
    m->net.opt.use_vulkan_compute = false;
    m->net.opt.num_threads = 1;
    m->net.opt.use_fp16_storage = false;
    m->net.opt.use_fp16_packed = false;
    m->net.opt.use_fp16_arithmetic = false;
    if (m->net.load_param(param) || m->net.load_model(bin) ||
        m->net.input_names().size() != 1 || m->net.output_names().size() != 1) {
        delete m;
        return -1;
    }
    g_model = m;
    return 0;
}

void det_unload(void)
{
    delete g_model;
    g_model = nullptr;
}

int det_loaded(void)
{
    return g_model ? (g_model->light ? 2 : 1) : 0;
}

int det_score(const unsigned char *jpeg, size_t n, const double quad[8], DetResult *res)
{
    memset(res, 0, sizeof(*res));
    res->score = -1;
    if (!g_model) return -1;
    double t0 = ms_now();
    int width = 0, height = 0, ch = 0;
    unsigned char *rgb = stbi_load_from_memory(jpeg, (int)n, &width, &height, &ch, 3);
    if (!rgb || width < 16 || height < 16) {
        stbi_image_free(rgb);
        return -2;
    }
    double t1 = ms_now();
    res->width = width;
    res->height = height;
    res->decode_ms = t1 - t0;

    /* quadrilateral (tl,tr,br,bl in % of the frame) -> straightened W x H image */
    double q[8];
    for (int k = 0; k < 4; k++) {
        q[2 * k] = quad[2 * k] * width / 100.0;
        q[2 * k + 1] = quad[2 * k + 1] * height / 100.0;
    }
    int W = (int)lround(fmax(dist(q[0], q[1], q[2], q[3]), dist(q[6], q[7], q[4], q[5])));
    int H = (int)lround(fmax(dist(q[0], q[1], q[6], q[7]), dist(q[2], q[3], q[4], q[5])));
    /* The zone is meant to be the build plate, which is square in reality: when it is not
       much longer than wide, straighten it into a square (plate seen from above) and run
       the model once. Clearly elongated zones keep their shape and are tiled. */
    if (fmax(W, H) <= 1.6 * fmin(W, H)) W = H = (int)fmax(W, H);
    if (W > width) W = width;
    if (H > height) H = height;
    if (W > H && W <= 1.6 * H) W = H;              /* frame clipping broke the square */
    if (H > W && H <= 1.6 * W) H = W;
    if (W < 16 || H < 16) {
        stbi_image_free(rgb);
        return -3;
    }
    const Quad Q(q);
    std::vector<unsigned char> img((size_t)W * H * 3);
    warp(rgb, width, height, Q, W, H, img.data());
    stbi_image_free(rgb);
    rgb = nullptr;
    const int x = 0, y = 0, w = W, h = H;

    /* overlapping square tiles along the long side */
    const int side = w < h ? w : h, longer = w > h ? w : h;
    const int span = longer < side * 4 ? longer : side * 4;
    const int margin = (longer - span) / 2;
    int count = 1;
    if (span > 1.2 * side) {
        count = (int)ceil(((double)span / side - 0.2) / 0.8);
        if (count < 2) count = 2;
    }
    ncnn::Mat in(g_model->size, g_model->size, 3);
    double best = -1;
    for (int i = 0; i < count; i++) {
        int pos = margin + (count == 1 ? (span - side) / 2 : (int)lround(i * ((double)(span - side) / (count - 1))));
        int tx = x + (w >= h ? pos : 0), ty = y + (h > w ? pos : 0);
        preprocess(img.data(), W, tx, ty, side, g_model->resized, in);
        ncnn::Extractor ex = g_model->net.create_extractor();
        ncnn::Mat out;
        if (ex.input(g_model->net.input_names()[0], in) || ex.extract(g_model->net.output_names()[0], out) ||
            out.empty())
            return -4;
        double p = ((const float *)out.data)[0];
        if (!(p >= 0 && p <= 1)) return -5;
        if (p > best) {
            best = p;
            const double cu[4] = {0, 1, 1, 0}, cv[4] = {0, 0, 1, 1};
            for (int k = 0; k < 4; k++) {
                double fx, fy;
                Q.map((tx + cu[k] * side) / (double)W, (ty + cv[k] * side) / (double)H, &fx, &fy);
                res->tile[2 * k] = 100.0 * fx / width;
                res->tile[2 * k + 1] = 100.0 * fy / height;
            }
        }
    }
    res->tiles = count;
    res->score = best;
    res->infer_ms = ms_now() - t1;
    return 0;
}

}  // extern "C"
