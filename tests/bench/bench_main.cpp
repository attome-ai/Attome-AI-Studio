// atm_bench: local performance check against the targets in the plan (F0 §5.1, §5.5, §5.6), followed by the zone
// profile of the run, so every slow number comes with the place the time went. Never gates CI.
//
//   atm_bench [--clips 10000] [--patches 2000]
//   atm_bench --export          only the export scenes of F1 §7.5 (writes test clips first)
//   atm_bench --decode          decoding speed: Media Foundation against the GPU's decoder (Vulkan Video)
//   atm_bench --raster          3D drawn off screen (raster.hpp): a layout scene at viewport and guide sizes

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "atm/api/engine.hpp"
#include "atm/api/server.hpp"
#include "atm/base/id.hpp"
#include "atm/base/profiler.hpp"
#include "atm/base/rational.hpp"
#include "atm/gpu/gpu.hpp"
#include "atm/gpu/raster.hpp"
#include "atm/gpu/video.hpp"
#include "atm/media/media.hpp"
#include "atm/render/render.hpp"

namespace {

using atm::api::Engine;
using atm::api::json;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

double ms_since(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }

struct Series {
  std::vector<double> us;
  template <class F> void time(F &&f) {
    const auto t0 = Clock::now();
    f();
    us.push_back(std::chrono::duration<double, std::micro>(Clock::now() - t0).count());
  }
  double pct(double p) {
    std::sort(us.begin(), us.end());
    return us.empty() ? 0.0 : us[std::min(us.size() - 1, size_t(p * double(us.size())))];
  }
};

int g_failed = 0;

void report(const char *what, double value, const char *unit, double target) {
  const bool ok = value <= target;
  g_failed += ok ? 0 : 1;
  std::printf("  %-52s %12.3f %-3s  target <= %-9g %s\n", what, value, unit, target, ok ? "ok" : "SLOW");
}

json must(Engine &e, const char *tool, const json &params) {
  auto r = e.call(tool, params);
  if (!r) {
    std::fprintf(stderr, "%s failed: %s\n", tool, r.error().message.c_str());
    std::exit(1);
  }
  return std::move(*r);
}

json clip_value(int index) {
  return {{"name", "clip " + std::to_string(index)},
          {"timing", {{"record_in", std::to_string(index * 2) + "s"}, {"duration", "2s"}, {"source_in", "0s"}}},
          {"media_ref", {{"type", "file"}, {"path", "media/a.mov"}, {"rate", "30000/1001"}}},
          {"transform", {{"position", {0.5, 0.5}}, {"scale", {1, 1}}, {"rotation", "0"}, {"opacity", 1.0}}}};
}

// A 10-op patch as an agent would send it: property edits on ten clips.
json edit_patch(const std::string &project, const std::vector<std::string> &clips, size_t round) {
  json ops = json::array();
  for (size_t k = 0; k < 10; ++k) {
    const std::string &id = clips[(round * 7919 + k * 104729) % clips.size()];
    if (k % 2 == 0)
      ops.push_back({{"op", "replace"}, {"path", id + "/transform/opacity"}, {"value", double(round % 100) / 100.0}});
    else
      ops.push_back({{"op", "replace"}, {"path", id + "/name"}, {"value", "take " + std::to_string(round)}});
  }
  return {{"project", project}, {"patch", {{"ops", std::move(ops)}}}};
}

void bench_rational() {
  std::printf("Rational Time\n");
  const atm::Rational a = *atm::Rational::make(1001, 30000), b = *atm::Rational::make(1, 48000);
  constexpr int kN = 10'000'000;
  atm::Rational t;
  auto t0 = Clock::now();
  for (int i = 0; i < kN; ++i)
    t = *add(t, (i & 1) ? a : b); // mixed rates: the denominators differ
  const double mixed = ms_since(t0);
  report("10 M mixed-rate additions", mixed, "ms", 1000.0);
  t = {};
  t0 = Clock::now();
  for (int i = 0; i < kN; ++i)
    t = *add(t, a);
  report("accumulating 29.97 fps frame durations, per add", ms_since(t0) * 1.0e6 / kN, "ns", 20.0);
  int64_t order = 0;
  t0 = Clock::now();
  for (int i = 0; i < kN; ++i)
    order += compare(a, (i & 1) ? b : t);
  report("compare (128-bit cross-multiply)", ms_since(t0) * 1.0e6 / kN, "ns", 20.0);
  std::printf("  (checksum %s %lld)\n", t.to_string().c_str(), static_cast<long long>(order));
}

// One 1080p frame of an adjustment layer with each effect, and of a wipe, against their references (a blur, a dissolve).
// The pixel passes run on the packed NV12 picture the renderer works in, so this is the cost the export pays per frame.
void bench_effects() {
  std::printf("\nEffects, wipe, push and zoom (1920 x 1080 frame, p50 of 40)\n");
  const auto frame_ms = [](atm::render::Composition comp, int64_t frame) {
    atm::render::Renderer renderer(std::move(comp), 1920, 1080);
    std::vector<uint8_t> out(atm::media::nv12_size(1920, 1080));
    (void)renderer.render(frame, out.data()); // the first frame opens fonts and allocates the scratch pictures
    Series s;
    for (int i = 0; i < 40; ++i)
      s.time([&] { (void)renderer.render(frame, out.data()); });
    return s.pct(0.5) / 1000.0;
  };
  const auto with_effect = [](const char *kind, float a, float b, float c) {
    atm::render::Composition comp;
    comp.frames = 60;
    atm::render::Layer adj;
    adj.clip_id = "clp_adj";
    adj.frames = 60;
    adj.is_adjustment = true;
    atm::render::Effect e;
    e.kind = kind;
    e.v[0] = a, e.v[1] = b, e.v[2] = c;
    adj.effects.push_back(e);
    comp.layers.push_back(std::move(adj));
    return comp;
  };
  const auto keyed_vignette = [&] { // strength animated by 50 keys: the cost of evaluating keyframes on top of the effect
    atm::render::Composition comp = with_effect("vignette", 0.6f, 0.5f, 0.4f);
    json keys = json::object();
    for (int i = 0; i < 50; ++i)
      keys["kf_" + std::to_string(i)] = {{"t", std::to_string(i) + "/3"}, {"v", i % 2 ? 0.8 : 0.2}, {"interp", "easing"}, {"ease", "ease_in_out_quad"}};
    atm::render::Effect &e = comp.layers[0].effects[0];
    e.def = atm::eval::find_effect("vignette");
    e.curve[0] = *atm::eval::parse_curve(keys, 1);
    return comp;
  };
  const auto two_clips = [](atm::eval::TransitionKind kind, int dir = 0) { // text clips: no files needed; they are cached after the first frame
    atm::render::Composition comp;
    comp.frames = 60;
    for (int i = 0; i < 2; ++i) {
      atm::render::Layer l;
      l.clip_id = i ? "clp_b" : "clp_a";
      l.is_text = true;
      l.text = i ? "B" : "A";
      l.text_size = 0.5f;
      l.frames = i ? 40 : 60;
      l.start_frame = i ? 20 : 0;
      comp.layers.push_back(std::move(l));
    }
    comp.layers[0].mix_with = 1;
    comp.layers[1].mixed_by = 0;
    comp.layers[0].mix_start = 20;
    comp.layers[0].mix_frames = 20;
    comp.layers[0].mix_kind = kind;
    comp.layers[0].mix_dir = dir;
    return comp;
  };
  report("blur 0.02 (reference), adjustment layer", frame_ms(with_effect("gaussian_blur", 0.02f, 0, 0), 10), "ms", 40.0);
  report("color grade, adjustment layer", frame_ms(with_effect("color_grade", 0.1f, 0.2f, 1.2f), 10), "ms", 2.0);
  report("vignette, adjustment layer", frame_ms(with_effect("vignette", 0.6f, 0.5f, 0.4f), 10), "ms", 3.0);
  report("vignette, strength animated by 50 keys", frame_ms(keyed_vignette(), 10), "ms", 3.0);
  report("sharpen (a blur and a pass over the luma), adjustment layer", frame_ms(with_effect("sharpen", 1.0f, 0.004f, 0), 10), "ms", 8.0);
  report("film grain, adjustment layer", frame_ms(with_effect("film_grain", 0.3f, 1.5f, 0), 10), "ms", 2.0);
  { // a LUT: a 17-point cube baked onto a YUV grid, one trilinear lookup per pixel
    const fs::path cube = fs::temp_directory_path() / atm::new_id("attome-bench-lut");
    {
      std::string t = "LUT_3D_SIZE 17\n";
      for (int b = 0; b < 17; ++b)
        for (int g = 0; g < 17; ++g)
          for (int r = 0; r < 17; ++r)
            t += std::to_string(float(r) / 16.0f * 0.9f) + " " + std::to_string(float(g) / 16.0f) + " " + std::to_string(0.1f + float(b) / 16.0f * 0.9f) + "\n";
      std::ofstream(cube, std::ios::binary) << t;
    }
    atm::render::Composition comp = with_effect("lut", 1.0f, 0, 0);
    comp.layers[0].effects[0].file = cube.string();
    report("lut (17-point cube), adjustment layer", frame_ms(std::move(comp), 10), "ms", 5.0);
    std::error_code ec;
    fs::remove(cube, ec);
  }
  { // chroma key: a clip with a key effect is drawn on its own (twice, to get its coverage) and keyed
    atm::render::Composition comp;
    comp.frames = 60;
    atm::render::Layer l;
    l.clip_id = "clp_t";
    l.frames = 60;
    l.is_text = true;
    l.text = "A";
    l.text_size = 0.5f;
    atm::render::Effect e;
    e.kind = "chroma_key";
    e.v[0] = 120.0f, e.v[1] = 0.25f, e.v[2] = 0.15f, e.v[3] = 1.0f;
    l.effects.push_back(e);
    comp.layers.push_back(std::move(l));
    atm::render::Composition no_detail = comp;
    no_detail.layers[0].effects[0].v[3] = 0.0f;
    report("chroma key, text clip (isolated pass included)", frame_ms(std::move(comp), 10), "ms", 12.0);
    report("chroma key, detail 0 (the thin-line pass skipped)", frame_ms(std::move(no_detail), 10), "ms", 8.0);
  }
  { // luma key: the same isolated pass as the chroma key, then a table lookup per pixel
    atm::render::Composition comp;
    comp.frames = 60;
    atm::render::Layer l;
    l.clip_id = "clp_t";
    l.frames = 60;
    l.is_text = true;
    l.text = "A";
    l.text_size = 0.5f;
    atm::render::Effect e;
    e.kind = "luma_key";
    e.v[0] = 0.0f, e.v[1] = 0.1f, e.v[2] = 0.1f;
    l.effects.push_back(e);
    comp.layers.push_back(std::move(l));
    report("luma key, text clip (isolated pass included)", frame_ms(std::move(comp), 10), "ms", 12.0);
  }
  report("dissolve (reference), two text clips", frame_ms(two_clips(atm::eval::TransitionKind::dissolve), 30), "ms", 20.0);
  report("wipe, two text clips", frame_ms(two_clips(atm::eval::TransitionKind::wipe), 30), "ms", 4.0);
  report("push, two text clips", frame_ms(two_clips(atm::eval::TransitionKind::push), 30), "ms", 4.0);
  report("slide, two text clips", frame_ms(two_clips(atm::eval::TransitionKind::slide), 30), "ms", 4.0);
  report("iris, two text clips", frame_ms(two_clips(atm::eval::TransitionKind::iris), 30), "ms", 5.0);
  report("zoom out, two text clips (the outgoing one shrinks over the incoming)", frame_ms(two_clips(atm::eval::TransitionKind::zoom, 1), 30), "ms", 6.0);
  report("zoom, two text clips (two bilinear resamples)", frame_ms(two_clips(atm::eval::TransitionKind::zoom), 30), "ms", 6.0);
}

void bench_profiler() {
  std::printf("\nProfiler\n");
  constexpr int kN = 10'000'000;
  auto t0 = Clock::now();
  for (int i = 0; i < kN; ++i) {
    ATM_PROFILE_SCOPE("bench.zone");
  }
  report("cost of one zone, switched on", ms_since(t0) * 1.0e6 / kN, "ns", 50.0);
  atm::prof::set_enabled(false);
  t0 = Clock::now();
  for (int i = 0; i < kN; ++i) {
    ATM_PROFILE_SCOPE("bench.zone");
  }
  report("cost of one zone, switched off at run time", ms_since(t0) * 1.0e6 / kN, "ns", 2.0);
  atm::prof::set_enabled(true);
}

// A test clip: a gradient with a moving bar, and a tone. Written once and reused by later runs.
std::string test_clip(const fs::path &dir, int width, int height, int seconds) {
  const fs::path path = dir / ("src_" + std::to_string(height) + "p_" + std::to_string(seconds) + "s.mp4");
  std::error_code ec;
  if (fs::exists(path, ec))
    return path.string();
  std::printf("  writing the test clip %s ...\n", path.filename().string().c_str());
  auto enc = atm::media::Encoder::create({path.string(), width, height, 30, 1, width * height * 6, true});
  if (!enc) {
    std::fprintf(stderr, "%s\n", enc.error().message.c_str());
    std::exit(1);
  }
  std::vector<uint8_t> px(size_t(width) * size_t(height) * 4), nv12(atm::media::nv12_size(width, height));
  std::vector<float> tone(1600 * 2, 0.1f);
  for (int f = 0; f < seconds * 30; ++f) {
    const int bar = f * width / (seconds * 30);
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x) {
        uint8_t *q = px.data() + (size_t(y) * size_t(width) + size_t(x)) * 4;
        const bool on = x >= bar && x < bar + width / 40;
        q[0] = on ? 255 : uint8_t(y * 255 / height);
        q[1] = on ? 255 : uint8_t(x * 255 / width);
        q[2] = on ? 255 : uint8_t((x + y + f) & 255);
        q[3] = 255;
      }
    atm::media::bgrx_to_nv12(px.data(), width, height, nv12.data());
    (void)(*enc)->video(nv12.data(), f);
    (void)(*enc)->audio(tone.data(), 1600);
  }
  (void)(*enc)->finish();
  return path.string();
}

// Exports `seconds` of a two-track sequence (a full-length bottom track, a half-transparent clip above it for the
// middle third) and returns the speed as a multiple of real time. With `effects`, the bottom clips have a blur, a colour
// grade and a vignette, and an adjustment layer grades everything at half amount. With `titles`, captions pop in word by
// word (two a second, outlined) under a boxed title, as in a short.
double export_scene(Engine &engine, const fs::path &dir, const std::string &clip, int width, int height, int seconds, bool effects = false,
                    bool titles = false) {
  const std::string project = (dir / ("Export" + std::to_string(height) + ".attome")).string();
  std::error_code ec;
  fs::remove_all(project, ec);
  const std::string seq =
      must(engine, "project.create", {{"path", project}, {"canvas", {{"width", width}, {"height", height}}}})["sequence"];
  const auto fx = [](const char *name, json params) { return json{{"effect", name}, {"enabled", true}, {"params", std::move(params)}}; };
  const auto clip_at = [&](int in, int dur, double opacity, bool with_effects = false) {
    json c{{"name", "c"},
           {"timing", {{"record_in", std::to_string(in) + "s"}, {"duration", std::to_string(dur) + "s"}, {"source_in", "0"}}},
           {"media_ref", {{"type", "file"}, {"path", clip}}},
           {"transform", {{"opacity", opacity}}}};
    if (with_effects)
      c["effects"] = {{"fx_1", fx("attome.gaussian_blur@1.0.0", {{"radius", 0.01}})},
                      {"fx_2", fx("attome.color_grade@1.0.0", {{"contrast", 0.2}, {"saturation", 1.3}})},
                      {"fx_3", fx("attome.vignette@1.0.0", {{"strength", 0.5}})}};
    return c;
  };
  json ops = json::array({{{"op", "add"}, {"path", seq + "/tracks/$new:v1"}, {"value", {{"kind", "video"}, {"name", "V1"}}}},
                          {{"op", "add"}, {"path", seq + "/tracks/$new:v2"}, {"value", {{"kind", "video"}, {"name", "V2"}}}}});
  const int part = seconds / 3;
  for (int t = 0; t < seconds; t += part) // the bottom track is cut every `part` seconds, as edited footage is
    ops.push_back({{"op", "add"}, {"path", "$new:v1/clips/$new:a" + std::to_string(t)}, {"value", clip_at(t, part, 1.0, effects)}});
  ops.push_back({{"op", "add"}, {"path", "$new:v2/clips/$new:b"}, {"value", clip_at(part, part, 0.5)}});
  if (titles) {
    json words = json::array();
    for (int w = 0; w < seconds * 2; ++w)
      words.push_back({{"text", "word" + std::to_string(w)}, {"at", std::to_string(w) + "/2"}});
    const auto text_clip = [&](json content) {
      return json{{"name", "t"},
                  {"timing", {{"record_in", "0s"}, {"duration", std::to_string(seconds) + "s"}, {"source_in", "0"}}},
                  {"media_ref", {{"type", "text"}}},
                  {"content", std::move(content)}};
    };
    json captions = text_clip({{"text", "captions"}, {"size", 0.08}, {"color", "#ffffff"}, {"bold", true}, {"word_pop", 1.0},
                               {"outline", {{"color", "#000000"}, {"width", 0.1}}}, {"words", words}});
    captions["transform"] = {{"position", {0.5, 0.75}}};
    json title = text_clip({{"text", "A title over the footage"}, {"size", 0.06}, {"color", "#ffd020"}, {"background", {{"color", "#202060"}, {"opacity", 0.6}}}});
    title["transform"] = {{"position", {0.5, 0.15}}};
    ops.push_back({{"op", "add"}, {"path", seq + "/tracks/$new:v4"}, {"value", {{"kind", "video"}, {"name", "Titles"}}}});
    ops.push_back({{"op", "add"}, {"path", seq + "/tracks/$new:v5"}, {"value", {{"kind", "video"}, {"name", "Captions"}}}});
    ops.push_back({{"op", "add"}, {"path", "$new:v4/clips/$new:title"}, {"value", title}});
    ops.push_back({{"op", "add"}, {"path", "$new:v5/clips/$new:captions"}, {"value", captions}});
  }
  if (effects) {
    ops.push_back({{"op", "add"}, {"path", seq + "/tracks/$new:v3"}, {"value", {{"kind", "video"}, {"name", "V3"}}}});
    ops.push_back({{"op", "add"},
                   {"path", "$new:v3/clips/$new:fx"},
                   {"value", {{"name", "grade"},
                              {"timing", {{"record_in", "0s"}, {"duration", std::to_string(seconds) + "s"}, {"source_in", "0"}}},
                              {"media_ref", {{"type", "adjustment"}}},
                              {"transform", {{"opacity", 0.5}}},
                              {"effects", {{"fx_1", fx("attome.color_grade@1.0.0", {{"brightness", 0.05}, {"saturation", 0.8}})}}}}}});
  }
  must(engine, "project.patch", {{"project", project}, {"patch", {{"ops", ops}}}});

  const auto t0 = Clock::now();
  const json job = must(engine, "render.sequence", {{"project", project}, {"output", (dir / "out.mp4").string()}});
  json state;
  do {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    state = must(engine, "jobs.get", {{"job_id", job["job_id"]}});
  } while (state["state"] == "running");
  const double wall = ms_since(t0) / 1000.0;
  if (state["state"] != "done") {
    std::fprintf(stderr, "export failed: %s\n", state.dump().c_str());
    std::exit(1);
  }
  std::printf("  encoder: %s\n", state.value("encoder", "?").c_str());
  if (state.contains("warning"))
    std::printf("  warning: %s\n", state["warning"].get<std::string>().c_str());
  must(engine, "project.close", {{"project", project}});
  return double(seconds) / wall;
}

int bench_export() {
  const fs::path dir = fs::temp_directory_path() / "attome-bench-export"; // kept: the test clips take a while to write
  fs::create_directories(dir);
  std::printf("Export (F1 §7.5 scenes, hardware H.264, wall time including encoder start)\n");
  const std::string hd = test_clip(dir, 1920, 1080, 20), uhd = test_clip(dir, 3840, 2160, 10);
  { // the encoder alone: one still frame, 600 times
    std::vector<uint8_t> px(atm::media::nv12_size(1920, 1080), 128);
    const auto t0 = Clock::now();
    auto enc = atm::media::Encoder::create({(dir / "enc.mp4").string(), 1920, 1080, 30, 1, 12'000'000, false});
    for (int f = 0; enc && f < 600; ++f)
      (void)(*enc)->video(px.data(), f);
    if (enc)
      (void)(*enc)->finish();
    std::printf("  %-52s %12.0f fps (%s)\n", "encoder only, 1080p, incl. start and finish", 600.0 / (ms_since(t0) / 1000.0),
                enc ? (*enc)->name().c_str() : "failed");
  }
  Engine engine({.fsync = false});
  atm::prof::reset();
  const double x1080 = export_scene(engine, dir, hd, 1920, 1080, 60);
  std::printf("  %-52s %12.2f x real time   target >= 4\n", "1080p30, 60 s, 2 tracks", x1080);
  const double x2160 = export_scene(engine, dir, uhd, 3840, 2160, 30);
  std::printf("  %-52s %12.2f x real time   target >= 1.5\n", "2160p30, 30 s, 2 tracks", x2160);
  const double fx2160 = export_scene(engine, dir, uhd, 3840, 2160, 30, true);
  std::printf("  %-52s %12.2f x real time   target >= 1\n", "2160p30, 30 s, effects and an adjustment layer", fx2160);
  const double titled = export_scene(engine, dir, hd, 1920, 1080, 60, false, true);
  std::printf("  %-52s %12.2f x real time   target >= 4\n", "1080p30, 60 s, 2 tracks, a title and captions", titled);
  const double down = export_scene(engine, dir, uhd, 1920, 1080, 30);
  std::printf("  %-52s %12.2f x real time   target >= 4\n", "2160p footage into 1080p30, 30 s, 2 tracks", down);
  std::printf("\nZone profile of the exports\n%s", atm::prof::format_report(atm::prof::snapshot()).c_str());
  return 0;
}

// Every frame of the export test clips decoded, by Media Foundation (as the renderer reads them now) and by the GPU's
// decoder with each picture read back to the CPU, in frames per second.
// The World viewport's work: a set of boxes (a stand-in for cast models) on the ground grid, drawn and read back each frame,
// at the sizes a viewport and a guide picture have. The read-back is the price of drawing on a device the UI does not own.
int bench_raster() {
  auto made = atm::gpu::Raster::create();
  if (!made) {
    std::printf("3D drawing: no GPU raster here (%s)\n", made.error().message.c_str());
    return 0;
  }
  auto &raster = **made;
  std::printf("3D drawing off screen on %s (ms a frame, mean of 120; boxes of 12 triangles each, and the grid)\n", raster.info().device.c_str());
  atm::prof::reset();
  if (!raster.set_mesh(1, atm::gpu::box_mesh({-0.3f, 0.0f, -0.3f}, {0.3f, 1.7f, 0.3f})) || !raster.set_mesh(2, atm::gpu::grid_lines(50.0f, 1.0f)))
    return 1;
  for (const int boxes : {20, 500}) {
    std::vector<atm::gpu::DrawItem> items(1);
    items[0].mesh = 2;
    items[0].id = 1;
    for (int i = 0; i < boxes; ++i) {
      atm::gpu::DrawItem b;
      b.mesh = 1;
      b.id = uint32_t(i + 2);
      b.model = atm::gpu::translation({float(i % 25) * 1.5f - 18.0f, 0.0f, -float(i / 25) * 1.5f});
      items.push_back(b);
    }
    for (const auto &[w, h] : {std::pair{1280, 720}, std::pair{1920, 1080}, std::pair{3840, 2160}}) {
      atm::gpu::RasterView view;
      view.width = w;
      view.height = h;
      view.view = atm::gpu::look_at({0.0f, 6.0f, 14.0f}, {0.0f, 0.5f, -10.0f});
      view.projection = atm::gpu::perspective(0.9f, float(w) / float(h), 0.1f, 200.0f);
      atm::gpu::RasterOut out;
      out.want_depth = true;
      atm::gpu::Timing t;
      if (!raster.render(view, items, out, &t)) // the first makes the targets
        return 1;
      double total = 0.0, read = 0.0;
      for (int f = 0; f < 120; ++f) {
        if (!raster.render(view, items, out, &t))
          return 1;
        total += t.total_us;
        read += t.download_us;
      }
      char name[96];
      std::snprintf(name, sizeof name, "%d boxes, %d x %d, colour + IDs + depth", boxes, w, h);
      std::printf("  %-52s %8.2f ms (copying out %.2f ms)\n", name, total / 120.0 / 1000.0, read / 120.0 / 1000.0);
    }
  }
  std::printf("\nZone profile\n%s", atm::prof::format_report(atm::prof::snapshot()).c_str());
  return 0;
}

int bench_decode() {
  const fs::path dir = fs::temp_directory_path() / "attome-bench-export"; // the export bench's clips, kept between runs
  fs::create_directories(dir);
  std::printf("Decoding (frames per second, every frame of the clip)\n");
  auto gpu = atm::gpu::Context::create();
  if (gpu)
    std::printf("  GPU: %s\n", (*gpu)->info().device.c_str());
  atm::prof::reset();
  for (const auto &[w, h, seconds] : {std::tuple{1920, 1080, 20}, std::tuple{3840, 2160, 10}}) {
    const std::string clip = test_clip(dir, w, h, seconds);
    const int frames = seconds * 30;
    {
      auto reader = atm::media::VideoReader::open(clip, 0, 0);
      const auto t0 = Clock::now();
      for (int f = 0; reader && f < frames; ++f)
        (void)(*reader)->frame_at(int64_t(f) * atm::media::kHnsPerSecond / 30);
      std::printf("  %-52s %12.0f fps\n", (std::to_string(h) + "p, Media Foundation").c_str(), frames / (ms_since(t0) / 1000.0));
    }
    if (!gpu)
      continue;
    auto stream = atm::media::VideoStream::open(clip);
    if (!stream)
      continue;
    auto decoder = atm::gpu::VideoDecoder::create(**gpu, (*stream)->sequence_header());
    if (!decoder) {
      std::printf("  GPU decoder: %s\n", decoder.error().message.c_str());
      continue;
    }
    std::vector<uint8_t> picture(atm::media::nv12_size(w, h));
    int shown = 0;
    const auto drain = [&] {
      atm::gpu::Picture p;
      while ((*decoder)->next(p).value_or(false)) {
        shown += (*decoder)->read(p, picture.data()) ? 1 : 0;
        (*decoder)->release(p);
      }
    };
    atm::media::Packet packet;
    const auto t0 = Clock::now();
    while ((*stream)->next(packet).value_or(false)) {
      if (!(*decoder)->decode(packet.data, packet.pts))
        break;
      drain();
    }
    (*decoder)->flush();
    drain();
    std::printf("  %-52s %12.0f fps (%d frames)\n", (std::to_string(h) + "p, GPU, read back to the CPU").c_str(), shown / (ms_since(t0) / 1000.0), shown);
  }
  std::printf("\nZone profile of the decoding\n%s", atm::prof::format_report(atm::prof::snapshot()).c_str());
  return 0;
}

// One 10 s clip exported plain, reversed, and at 2x with the pitch kept (the sound is stretched): how much slower than plain each is.
int bench_modes() {
  const fs::path dir = fs::temp_directory_path() / "attome-bench-export";
  fs::create_directories(dir);
  std::printf("Clip modes (1080p30, 10 s clip, hardware H.264, wall time)\n");
  const std::string hd = test_clip(dir, 1920, 1080, 20);
  Engine engine({.fsync = false});
  atm::prof::reset();
  const auto run = [&](const char *name, json timing_extra, int seconds) {
    const std::string project = (dir / "Modes.attome").string();
    std::error_code ec;
    fs::remove_all(project, ec);
    const std::string seq = must(engine, "project.create", {{"path", project}, {"canvas", {{"width", 1920}, {"height", 1080}}}})["sequence"];
    json timing = {{"record_in", "0s"}, {"duration", std::to_string(seconds) + "s"}, {"source_in", "0"}};
    for (auto it = timing_extra.begin(); it != timing_extra.end(); ++it)
      timing[it.key()] = it.value();
    json ops = json::array({{{"op", "add"}, {"path", seq + "/tracks/$new:v1"}, {"value", {{"kind", "video"}, {"name", "V1"}}}}});
    ops.push_back({{"op", "add"}, {"path", "$new:v1/clips/$new:a"}, {"value", {{"name", "c"}, {"timing", timing}, {"media_ref", {{"type", "file"}, {"path", hd}}}}}});
    must(engine, "project.patch", {{"project", project}, {"patch", {{"ops", ops}}}});
    const auto t0 = Clock::now();
    const json job = must(engine, "render.sequence", {{"project", project}, {"output", (dir / "out.mp4").string()}});
    json state;
    do {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      state = must(engine, "jobs.get", {{"job_id", job["job_id"]}});
    } while (state["state"] == "running");
    const double wall = ms_since(t0) / 1000.0;
    must(engine, "project.close", {{"project", project}});
    std::printf("  %-52s %12.2f x real time\n", name, double(seconds) / wall);
  };
  run("plain", json::object(), 10);
  run("reversed", {{"reverse", true}}, 10);
  run("2x, pitch kept (10 s of film from 20 s of file)", {{"speed", 2.0}}, 10);
  std::printf("\nZone profile\n%s", atm::prof::format_report(atm::prof::snapshot()).c_str());
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  int clip_count = 10000, patch_count = 2000;
  for (int i = 1; i < argc; ++i)
    if (!std::strcmp(argv[i], "--modes")) {
      atm::prof::set_thread_name("atm-bench");
      return bench_modes();
    } else if (!std::strcmp(argv[i], "--export")) {
      atm::prof::set_thread_name("atm-bench");
      return bench_export();
    } else if (!std::strcmp(argv[i], "--decode")) {
      atm::prof::set_thread_name("atm-bench");
      return bench_decode();
    } else if (!std::strcmp(argv[i], "--raster")) {
      atm::prof::set_thread_name("atm-bench");
      return bench_raster();
    }
  for (int i = 1; i + 1 < argc; i += 2) {
    if (!std::strcmp(argv[i], "--clips"))
      clip_count = std::atoi(argv[i + 1]);
    if (!std::strcmp(argv[i], "--patches"))
      patch_count = std::atoi(argv[i + 1]);
  }
  atm::prof::set_thread_name("atm-bench");
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-bench");
  fs::create_directories(dir);
  const std::string project = (dir / "Bench.attome").string();

  bench_rational();
  bench_profiler();
  bench_effects();
  atm::prof::reset();

  std::vector<std::string> clips;
  Series apply, dry, undo, redo, durable;
  {
    Engine engine({.fsync = false});
    const std::string seq = must(engine, "project.create", {{"path", project}, {"rate", "30000/1001"}})["sequence"];

    std::printf("\nDocument of %d clips on 20 tracks (journal without fsync)\n", clip_count);
    auto t0 = Clock::now();
    json track_ops = json::array();
    for (int t = 0; t < 20; ++t)
      track_ops.push_back({{"op", "add"}, {"path", seq + "/tracks/$new:t" + std::to_string(t)},
                           {"value", {{"kind", "video"}, {"name", "V" + std::to_string(t + 1)}}}});
    const json tracks = must(engine, "project.patch", {{"project", project}, {"patch", {{"ops", track_ops}}}})["id_map"];
    for (int first = 0; first < clip_count; first += 500) { // 500 clips per patch, spread over the tracks
      json ops = json::array();
      for (int i = first; i < std::min(first + 500, clip_count); ++i)
        ops.push_back({{"op", "add"},
                       {"path", tracks["$new:t" + std::to_string(i % 20)].get<std::string>() + "/clips/$new:c" +
                                    std::to_string(i)},
                       {"value", clip_value(i / 20)}});
      const json r = must(engine, "project.patch", {{"project", project}, {"patch", {{"ops", std::move(ops)}}}});
      for (const auto &id : r["id_map"])
        clips.push_back(id);
    }
    std::printf("  built in %.1f ms (%zu objects)\n", ms_since(t0),
                must(engine, "project.inspect", {{"project", project}})["data"]["objects"].get<size_t>());

    atm::prof::reset(); // measure the steady state, not the build
    for (int i = 0; i < patch_count; ++i) {
      json params = edit_patch(project, clips, size_t(i));
      apply.time([&] { must(engine, "project.patch", params); });
    }
    for (int i = 0; i < patch_count; ++i) {
      json params = edit_patch(project, clips, size_t(i) + 50000);
      params["dry_run"] = true;
      dry.time([&] { must(engine, "project.patch", params); });
    }
    const json steps = {{"project", project}};
    for (int i = 0; i < 500; ++i)
      undo.time([&] { must(engine, "project.undo", steps); });
    for (int i = 0; i < 500; ++i)
      redo.time([&] { must(engine, "project.redo", steps); });
    report("10-op patch, p50", apply.pct(0.50), "us", 1000.0);
    report("10-op patch, p99", apply.pct(0.99), "us", 5000.0);
    report("10-op dry run, p50", dry.pct(0.50), "us", 1000.0);
    report("undo one ChangeSet, p50", undo.pct(0.50), "us", 1000.0);
    report("redo one ChangeSet, p50", redo.pct(0.50), "us", 1000.0);

    // A timing edit runs the track-overlap rule over the whole track.
    Series retime;
    for (int i = 0; i < 500; ++i) {
      const json params = {{"project", project},
                           {"patch", {{"ops", json::array({{{"op", "replace"},
                                                            {"path", clips[size_t(i) * 13 % clips.size()] +
                                                                         "/timing/duration"},
                                                            {"value", i % 2 ? "1.5s" : "2s"}}})}}}};
      retime.time([&] { must(engine, "project.patch", params); });
    }
    report("retime one clip (overlap check on its track), p50", retime.pct(0.50), "us", 1000.0);

    t0 = Clock::now();
    must(engine, "project.save", {{"project", project}});
    report("save (serialize + hash + fsync + rename)", ms_since(t0), "ms", 1000.0);
  } // the engine goes away; edits after the save stay in the journal only

  {
    std::printf("\nDurability and recovery\n");
    Engine engine({.fsync = true});
    auto t0 = Clock::now();
    const json info = must(engine, "project.inspect", {{"project", project}});
    report("open + journal replay", ms_since(t0), "ms", 2000.0);
    std::printf("  (%zu objects, %zu records replayed)\n", info["data"]["objects"].get<size_t>(),
                info["data"]["recovered"].get<size_t>());
    for (int i = 0; i < 200; ++i) {
      json params = edit_patch(project, clips, size_t(i) + 90000);
      durable.time([&] { must(engine, "project.patch", params); });
    }
    report("10-op patch acknowledged after fsync, p50", durable.pct(0.50), "us", 20000.0);

    std::printf("\nDaemon round trip (named pipe / Unix socket, writer thread)\n");
#if defined(_WIN32)
    const std::string endpoint = "\\\\.\\pipe\\" + atm::new_id("attome-bench");
#else
    const std::string endpoint = (dir / "bench.sock").string();
#endif
    atm::api::Server server(engine);
    auto listener = atm::api::Listener::listen(endpoint);
    if (!listener) {
      std::fprintf(stderr, "listen failed: %s\n", listener.error().message.c_str());
      return 1;
    }
    std::thread accept([&] { server.serve(*listener); });
    {
      auto stream = atm::api::connect(endpoint);
      atm::api::FrameReader reader(*stream);
      std::string body;
      const std::string get = json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "project.get"},
                                   {"params", {{"project", project}, {"id", clips[42 % clips.size()]}}}}
                                  .dump();
      Series trip;
      for (int i = 0; i < 5000; ++i)
        trip.time([&] {
          atm::api::write_frame(*stream, get);
          reader.read(body);
        });
      report("project.get round trip, p50", trip.pct(0.50), "us", 1000.0);
      report("project.get round trip, p99", trip.pct(0.99), "us", 5000.0);
    }
    listener->close();
    accept.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(20)); // let the connection thread finish its last frame
  }

  std::printf("\nZone profile of this run (steady state; the build of the document is excluded)\n%s",
              atm::prof::format_report(atm::prof::snapshot()).c_str());
  std::error_code ec;
  fs::remove_all(dir, ec);
  std::printf("\n%s\n", g_failed ? "Some numbers miss their target; the profile above shows where the time goes."
                                 : "Every number meets its target.");
  return 0;
}
