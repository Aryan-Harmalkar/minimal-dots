// ndepth: depth maps for nwall's "subject first" wallpaper reveal. Depth Anything V2 Small (ONNX Runtime) turns a
// picture into a small grey PNG where near is bright: the character or main object first, the far scene last.
// nwall's low-priority cache pass runs it once per wallpaper; nothing else uses it.
//   ndepth IN OUT     one picture
//   ndepth --batch    "IN<TAB>OUT" lines on stdin, each OUT answered on stdout when written
//   ndepth --selftest
// The model ($XDG_DATA_HOME/niri-dots/models, `make model`) is Apache-2.0: github.com/DepthAnything/Depth-Anything-V2
#include <onnxruntime_cxx_api.h>
#include <cairo.h>
#include "image.hpp"
#include "xdg.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <sys/resource.h>

struct Config {
    std::string model = "niri-dots/models/depth-anything-v2-small-fp16.onnx";  // under $XDG_DATA_HOME
    int in_w = 518, patch = 14;   // the model's input: this wide, sides a multiple of the patch
    int out_w = 480;              // the map nwall reads (it scales it to the screen)
    int threads = 2;              // enough at the lowest priority, and the machine stays quiet
    double lo = 0.02, hi = 0.98;  // depth percentiles mapped to 0 and 255: a few stray pixels don't flatten the rest
    float mean[3] = {0.485f, 0.456f, 0.406f}, sdev[3] = {0.229f, 0.224f, 0.225f};  // the model's input normalization
} cfg;

// The model's input size for a w x h picture: in_w wide, height in proportion, both multiples of the patch.
std::pair<int, int> input_size(int w, int h) {
    int iw = cfg.in_w / cfg.patch * cfg.patch;
    int ih = std::max(cfg.patch, int(std::lround(double(iw) * h / w / cfg.patch)) * cfg.patch);
    return {iw, ih};
}

// The model's depth (bigger = nearer) to 0..255, its lo..hi percentiles stretched over the range.
std::vector<uint8_t> normalize_depth(const std::vector<float>& d) {
    std::vector<float> s = d;
    std::sort(s.begin(), s.end());
    float lo = s[size_t(cfg.lo * (s.size() - 1))], hi = s[size_t(cfg.hi * (s.size() - 1))];
    std::vector<uint8_t> out(d.size());
    for (size_t i = 0; i < d.size(); i++)
        out[i] = uint8_t(std::lround(std::clamp((d[i] - lo) / std::max(hi - lo, 1e-6f), 0.0f, 1.0f) * 255));
    return out;
}

cairo_surface_t* scaled(cairo_surface_t* s, int w, int h) {  // s stretched to w x h
    cairo_surface_t* o = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    cairo_t* cr = cairo_create(o);
    cairo_scale(cr, double(w) / cairo_image_surface_get_width(s), double(h) / cairo_image_surface_get_height(s));
    cairo_set_source_surface(cr, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(o);
    return o;
}

struct Model {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "ndepth"};
    Ort::Session session{nullptr};
    std::string in_name, out_name;
    bool half = false;  // fp16 input / output

    explicit Model(const std::string& path) {
        Ort::SessionOptions o;
        o.SetIntraOpNumThreads(cfg.threads);
        o.SetInterOpNumThreads(1);
        o.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        session = Ort::Session(env, path.c_str(), o);
        Ort::AllocatorWithDefaultOptions a;
        in_name = session.GetInputNameAllocated(0, a).get();
        out_name = session.GetOutputNameAllocated(0, a).get();
        half = session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16;
    }

    bool run(const std::string& in, const std::string& out) {
        cairo_surface_t* img = load_image(in, cfg.in_w);
        if (!img) return false;
        auto [iw, ih] = input_size(cairo_image_surface_get_width(img), cairo_image_surface_get_height(img));
        cairo_surface_t* s = scaled(img, iw, ih);
        cairo_surface_destroy(img);
        const unsigned char* px = cairo_image_surface_get_data(s);
        int stride = cairo_image_surface_get_stride(s);
        std::vector<float> x(size_t(3) * iw * ih);  // NCHW, normalized
        for (int y = 0; y < ih; y++)
            for (int c = 0; c < iw; c++) {
                uint32_t p;
                memcpy(&p, px + size_t(y) * stride + size_t(c) * 4, 4);
                float rgb[3] = {(p >> 16 & 255) / 255.0f, (p >> 8 & 255) / 255.0f, (p & 255) / 255.0f};
                for (int k = 0; k < 3; k++) x[(size_t(k) * ih + y) * iw + c] = (rgb[k] - cfg.mean[k]) / cfg.sdev[k];
            }
        cairo_surface_destroy(s);
        std::array<int64_t, 4> shape{1, 3, ih, iw};
        Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        std::vector<Ort::Float16_t> xh;
        Ort::Value input{nullptr};
        if (half) {
            xh.reserve(x.size());
            for (float v : x) xh.emplace_back(v);
            input = Ort::Value::CreateTensor<Ort::Float16_t>(mem, xh.data(), xh.size(), shape.data(), shape.size());
        } else input = Ort::Value::CreateTensor<float>(mem, x.data(), x.size(), shape.data(), shape.size());
        const char* ins[] = {in_name.c_str()};
        const char* outs[] = {out_name.c_str()};
        auto r = session.Run(Ort::RunOptions{nullptr}, ins, &input, 1, outs, 1);
        auto info = r[0].GetTensorTypeAndShapeInfo();
        auto dims = info.GetShape();  // [1, h, w] (or [1, 1, h, w])
        int oh = int(dims[dims.size() - 2]), ow = int(dims[dims.size() - 1]);
        std::vector<float> d(size_t(oh) * ow);
        if (info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
            const Ort::Float16_t* p = r[0].GetTensorData<Ort::Float16_t>();
            for (size_t i = 0; i < d.size(); i++) d[i] = p[i].ToFloat();
        } else std::copy_n(r[0].GetTensorData<float>(), d.size(), d.begin());
        return write_map(normalize_depth(d), ow, oh, out);
    }

    static bool write_map(const std::vector<uint8_t>& g, int w, int h, const std::string& out) {  // grey PNG, out_w wide
        cairo_surface_t* m = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
        unsigned char* p = cairo_image_surface_get_data(m);
        int stride = cairo_image_surface_get_stride(m);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                uint32_t v = g[size_t(y) * w + x], px = v << 16 | v << 8 | v;
                memcpy(p + size_t(y) * stride + size_t(x) * 4, &px, 4);
            }
        cairo_surface_mark_dirty(m);
        int oh = std::max(1, int(std::lround(double(cfg.out_w) * h / w)));
        cairo_surface_t* o = scaled(m, cfg.out_w, oh);
        cairo_surface_destroy(m);
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(out).parent_path(), ec);
        std::string tmp = out + ".tmp";
        bool ok = cairo_surface_write_to_png(o, tmp.c_str()) == CAIRO_STATUS_SUCCESS;
        cairo_surface_destroy(o);
        if (ok) std::filesystem::rename(tmp, out, ec);
        return ok && !ec;
    }
};

void selftest() {
    auto [w, h] = input_size(1920, 1080);
    assert(w == 518 && h % 14 == 0 && std::abs(h - 291) <= 7);
    auto [w2, h2] = input_size(100, 10000);  // tall: still at least a patch, a multiple of it
    assert(w2 == 518 && h2 % 14 == 0);
    std::vector<float> d(100);
    for (int i = 0; i < 100; i++) d[i] = float(i);
    d[0] = -1e6f;  // a stray value: the percentiles keep it from flattening the rest
    auto g = normalize_depth(d);
    assert(g[0] == 0 && g[99] == 255 && g[50] > 100 && g[50] < 155);
    for (int i = 3; i < 99; i++) assert(g[i] >= g[i - 1]);  // order kept: nearer stays brighter
    puts("selftest ok");
}

int main(int argc, char** argv) {
    std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "--selftest") { selftest(); return 0; }
    setpriority(PRIO_PROCESS, 0, 19);
    std::string model = data_home() + "/" + cfg.model;
    if (!std::filesystem::exists(model)) { fprintf(stderr, "ndepth: no model at %s (make -C depth model)\n", model.c_str()); return 1; }
    try {
        Model m(model);
        if (cmd == "--batch") {
            for (std::string line; std::getline(std::cin, line);) {
                size_t tab = line.find('\t');
                if (tab == std::string::npos) continue;
                if (!m.run(line.substr(0, tab), line.substr(tab + 1))) {
                    fprintf(stderr, "ndepth: cannot read %s\n", line.substr(0, tab).c_str());
                    std::ofstream{line.substr(tab + 1)};  // an empty map: not tried again every cache pass, nwall uses another transition
                }
                std::cout << line.substr(tab + 1) << std::endl;
            }
            return 0;
        }
        if (argc == 3) return m.run(argv[1], argv[2]) ? 0 : 1;
    } catch (const Ort::Exception& e) {
        fprintf(stderr, "ndepth: %s\n", e.what());
        return 1;
    }
    fprintf(stderr, "usage: ndepth IN OUT | --batch | --selftest\n");
    return 2;
}
