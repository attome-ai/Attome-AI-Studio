#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <filesystem>

#include "atm/api/gen_comfy.hpp"
#include "atm/base/id.hpp"
#include "atm/storage/file.hpp"
#include "../../atm_media/tests/test_clip.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

// A ComfyUI in memory: it takes an upload, queues a prompt, says "not yet" once, then finishes with one video.
struct FakeComfy final : atm::net::Transport {
  std::vector<std::string> urls;
  json graph;
  int history_calls = 0;
  bool refuse_models = false, fail_run = false;
  // What a real ComfyUI says while it runs; then the socket closes.
  atm::Result<void> listen(const std::string &url, const std::function<bool(std::string_view)> &on_text, const std::atomic<bool> *) override {
    listened = url.substr(url.find('/', 8));
    for (const char *message : {R"({"type":"status","data":{"status":{}}})", R"({"type":"executing","data":{"node":"unet"}})",
                                R"({"type":"executing","data":{"node":"sample"}})", R"({"type":"progress","data":{"node":"sample","value":3,"max":8}})",
                                R"({"type":"executing","data":{"node":"dec"}})"})
      on_text(message);
    return {};
  }
  std::string listened;
  atm::Result<atm::net::Response> get(const atm::net::Request &request, const atm::net::OnResponse &on_response, const atm::net::Sink &sink) override {
    urls.push_back(request.url.substr(request.url.find('/', 8)));
    const std::string &path = urls.back();
    atm::net::Response r;
    r.status = 200;
    std::string body = "{}";
    if (path == "/system_stats") {
      body = R"({"system":{"comfyui_version":"0.38.0"},"devices":[{"name":"cuda:0 TEST","vram_total":34190458880}]})";
    } else if (path == "/upload/image") {
      CHECK(request.content_type.rfind("multipart/form-data; boundary=", 0) == 0);
      CHECK((request.body.find("PICTURE") != std::string::npos || request.body.find("ftyp") != std::string::npos)); // a file, or an MP4
      body = R"({"name":"up.jpg","subfolder":"","type":"input"})";
    } else if (path == "/prompt") {
      graph = json::parse(request.body)["prompt"];
      if (refuse_models) {
        r.status = 400;
        body = R"({"error":{"type":"prompt_outputs_failed_validation"},"node_errors":{"unet":{"errors":[{"type":"value_not_in_list"}]}}})";
      } else {
        body = R"({"prompt_id":"p1"})";
      }
    } else if (path == "/history/p1") {
      if (++history_calls == 1)
        body = "{}";
      else if (fail_run)
        body = R"({"p1":{"status":{"status_str":"error","completed":false,"messages":[["execution_error",{"node_type":"SamplerCustomAdvanced","exception_message":"CUDA out of memory"}]]}}})";
      else
        body = R"({"p1":{"status":{"status_str":"success","completed":true},"outputs":{"save":{"images":[{"filename":"run_00001_.mp4","subfolder":"attome","type":"output"}]}}}})";
    } else if (path.rfind("/view?", 0) == 0) {
      body = "NOT REALLY A VIDEO";
    }
    r.content_length = int64_t(body.size());
    if (!on_response || on_response(r))
      if (sink)
        sink(reinterpret_cast<const uint8_t *>(body.data()), body.size());
    return r;
  }
};

} // namespace

TEST_CASE("comfyui: one generate_video step becomes one ComfyUI graph, and its video comes back", "[gen][comfyui]") {
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-comfy");
  fs::create_directories(dir);
  auto server = std::make_shared<FakeComfy>();
  atm::api::ComfyProvider comfy("127.0.0.1:8188/", server);
  comfy.poll_ms = 0;
  const char *h3 = "minimax-h3.fl2va.turbo8-int8";
  CHECK(comfy.offers(h3, "generate_video"));
  CHECK_FALSE(comfy.offers(h3, "sample")); // ComfyUI cannot be opened into the blocks from outside
  CHECK_FALSE(comfy.offers("attome-mock", "generate_video"));
  const json status = comfy.status();
  CHECK(status["reachable"] == true);
  CHECK(status["version"] == "0.38.0");
  CHECK(status["address"] == "http://127.0.0.1:8188");

  REQUIRE(atm::storage::atomic_write(dir / "start.jpg", "PICTURE"));
  atm::gen::StepRequest request;
  request.run_id = "run_1";
  request.kind = "generate_video";
  request.model = h3;
  request.settings = {{"steps", 8}, {"attention", "int8"}};
  request.inputs = {{"prompt", "A robot walks"}, {"seed", 7}, {"seconds", 5}, {"width", 1280}, {"height", 704}, {"start_image", (dir / "start.jpg").string()}};
  request.outputs = {{"video", (dir / "video.mp4").string()}, {"last_frame", (dir / "last_frame.jpg").string()}};
  std::mutex said_mutex;
  std::vector<std::string> said;
  request.progress = [&](std::string_view phase, int at, int of) {
    std::lock_guard lock(said_mutex);
    said.push_back(std::string(phase) + (of > 0 ? " " + std::to_string(at) + "/" + std::to_string(of) : ""));
  };
  REQUIRE(comfy.run(request));
  CHECK(*atm::storage::read_file(dir / "video.mp4") == "NOT REALLY A VIDEO");
  // What was heard on the WebSocket became progress: the node that runs, and the sampler's step.
  CHECK(server->listened == "/ws?clientId=run_1");
  CHECK(std::find(said.begin(), said.end(), "loading the model") != said.end());
  CHECK(std::find(said.begin(), said.end(), "sampling 3/8") != said.end());
  CHECK(std::find(said.begin(), said.end(), "decoding") != said.end());
  request.progress = nullptr;
  CHECK(server->history_calls == 2);
  // The graph: the catalog's file names, the Turbo add-on, INT8 attention, the model's frame grid, the start picture.
  const json &g = server->graph;
  CHECK(g["unet"]["inputs"]["unet_name"] == "minimax_h3_fl2va_pruned_int8_convrot.safetensors");
  CHECK(g["vae"]["inputs"]["vae_name"] == "minimax_h3_video_vae_int8_convrot.safetensors");
  CHECK(g["avae"]["inputs"]["vae_name"] == "minimax_h3_audio_vae_fp32.safetensors");
  CHECK(g["lora"]["inputs"]["lora_name"] == "minimax_h3_fl2v_turbo_8step_v1.0_comfyui_bf16.safetensors");
  CHECK(g["attn"]["class_type"] == "ModelAttentionBackend");
  CHECK(g["sigmas"]["inputs"]["steps"] == 8);
  CHECK(g["sigmas"]["inputs"]["model"] == json::array({"attn", 0}));
  CHECK(g["cond"]["inputs"]["length"] == 124);
  CHECK(g["cond"]["inputs"]["first_frame"] == json::array({"first", 0}));
  CHECK(g["first"]["inputs"]["image"] == "up.jpg");
  CHECK(g["noise"]["inputs"]["noise_seed"] == 7);
  CHECK(server->urls.back() == "/view?filename=run_00001_.mp4&subfolder=attome&type=output");

  request.settings["attention"] = "default";
  request.inputs.erase("start_image");
  server->history_calls = 0;
  REQUIRE(comfy.run(request));
  CHECK_FALSE(server->graph.contains("attn"));
  CHECK_FALSE(server->graph.contains("first"));

  // FastH3 is the same graph with its own checkpoint and no add-on.
  request.model = "fasth3.8step-v2.int8";
  CHECK(comfy.offers(request.model, "generate_video"));
  server->history_calls = 0;
  REQUIRE(comfy.run(request));
  CHECK(server->graph["unet"]["inputs"]["unet_name"] == "fastvideo_fasth3_8step_v2_pruned_int8_convrot.safetensors");
  CHECK_FALSE(server->graph.contains("lora"));
  CHECK(server->graph["sigmas"]["inputs"]["model"] == json::array({"unet", 0}));
  CHECK(server->graph["vae"]["inputs"]["vae_name"] == "minimax_h3_video_vae_int8_convrot.safetensors");
  request.model = h3;

  server->refuse_models = true; // ComfyUI cannot see the model files
  auto refused = comfy.run(request);
  REQUIRE_FALSE(refused);
  CHECK(refused.error().rule == "E_MODEL_FILE");
  CHECK(refused.error().hint.find("extra_model_paths") != std::string::npos);
  server->refuse_models = false;
  server->fail_run = true;
  server->history_calls = 0;
  auto failed = comfy.run(request);
  REQUIRE_FALSE(failed);
  CHECK(failed.error().rule == "E_MEMORY");

  std::atomic<bool> cancel{true};
  request.cancel = &cancel;
  auto stopped = comfy.run(request);
  REQUIRE_FALSE(stopped);
  CHECK(stopped.error().rule == "E_CANCELLED");
  CHECK(server->urls.back() == "/interrupt");
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("comfyui: continuation, voice, the final stage and the memory options change the H3 graph", "[gen][comfyui]") {
  const fs::path dir = fs::temp_directory_path() / atm::new_id("attome-comfy-h3");
  fs::create_directories(dir);
  auto server = std::make_shared<FakeComfy>();
  atm::api::ComfyProvider comfy("127.0.0.1:8188", server);
  comfy.poll_ms = 0;
  write_clip((dir / "before.mp4").string(), 320, 240, 36); // 36 frames at 30 fps: 1.2 s
  REQUIRE(atm::storage::atomic_write(dir / "voice.wav", "PICTURE"));
  REQUIRE(atm::storage::atomic_write(dir / "start.jpg", "PICTURE"));
  const auto request = [&](json settings, json inputs) {
    atm::gen::StepRequest r;
    r.run_id = "run_h3";
    r.kind = "generate_video";
    r.model = "minimax-h3.fl2va.turbo8-int8";
    r.settings = std::move(settings);
    r.inputs = std::move(inputs);
    r.outputs = {{"video", (dir / "video.mp4").string()}};
    return r;
  };
  const json base = {{"prompt", "Two people talk"}, {"seed", 3}, {"seconds", 15}, {"width", 480}, {"height", 832}};
  // The default is still the plain template graph: nothing of the new options is in it.
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}}, base)));
  for (const char *absent : {"guide", "cv", "voice", "sep", "up", "sample2", "sparse", "chunk", "lowvram"})
    CHECK_FALSE(server->graph.contains(absent));
  CHECK(server->graph["dec"]["inputs"]["samples"] == json::array({"sample", 0}));
  CHECK(server->graph["cond"]["class_type"] == "MiniMaxH3ImageToVideo");
  // Without them the sampler, the schedule and the few-step add-on are what they always were (every look, anime too, stays the same).
  CHECK(server->graph["select"]["inputs"]["sampler_name"] == "res_multistep");
  CHECK(server->graph["sigmas"]["inputs"]["scheduler"] == "simple");
  CHECK(server->graph["lora"]["inputs"]["strength_model"] == 1.0);
  CHECK(server->graph["lora"]["inputs"]["lora_name"] == "minimax_h3_fl2v_turbo_8step_v1.0_comfyui_bf16.safetensors");
  CHECK_FALSE(server->graph.contains("realism"));
  CHECK(server->graph["cond"]["inputs"]["prompt"] == "Two people talk");

  // The add-ons for live-action people: another few-step add-on in place of the model's own, the realism add-on after it, and
  // the realism add-on's trigger word at the start of the prompt (once).
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}, {"speed_lora", "turbo_v4"}, {"realism_lora", 0.8}}, base)));
  CHECK(server->graph["lora"]["inputs"]["lora_name"] == "minimax_h3_turbo_v4_step600_ema.safetensors");
  CHECK(server->graph["realism"]["inputs"]["lora_name"] == "h3-realism-people-t2v-i2v-r2v.safetensors");
  CHECK(server->graph["realism"]["inputs"]["strength_model"] == 0.8);
  CHECK(server->graph["realism"]["inputs"]["model"] == json::array({"lora", 0}));
  CHECK(server->graph["cond"]["inputs"]["prompt"] == "r34l1sm, Two people talk");
  json triggered = base;
  triggered["prompt"] = "r34l1sm, Two people talk";
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}, {"realism_lora", 1.0}}, triggered)));
  CHECK(server->graph["cond"]["inputs"]["prompt"] == "r34l1sm, Two people talk");

  // A schedule asked for (the photoreal recipe uses euler with beta).
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}, {"sampler", "euler"}, {"scheduler", "beta"}}, base)));
  CHECK(server->graph["select"]["inputs"]["sampler_name"] == "euler");
  CHECK(server->graph["sigmas"]["inputs"]["scheduler"] == "beta");

  // A continuation: the last 22 frames and the sound under them anchor frame 0, and the sampler follows the guided prompt.
  json cont = base;
  cont["continue_from"] = (dir / "before.mp4").string();
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}}, cont)));
  const json &g = server->graph;
  CHECK(g["cv"]["class_type"] == "LoadVideo");
  CHECK(g["ci"]["inputs"]["length"] == 22);
  CHECK(g["ci"]["inputs"]["batch_index"] == 7); // 1.2 s at 24 fps is 29 frames: the last 22 start at 7
  CHECK(g["guide"]["class_type"] == "MiniMaxH3AddGuide");
  CHECK(g["guide"]["inputs"]["frame_idx"] == 0);
  CHECK(g["guide"]["inputs"]["positive"] == json::array({"cond", 0}));
  CHECK(g["guider"]["inputs"]["conditioning"] == json::array({"guide", 0}));
  CHECK(g["cond"]["inputs"]["length"] == 362); // 15 s: 360 frames, up to the 17k + 5 grid

  // The final stage: enlarge the latent, refine it with a short second pass, decode that.
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}, {"stage", "final"}, {"final_megapixels", 2.0}}, base)));
  CHECK(server->graph["up"]["class_type"] == "MinimaxH3LatentUpscaler3D");
  CHECK(server->graph["up"]["inputs"]["latent"] == json::array({"sep", 0}));
  CHECK(server->graph["sample2"]["inputs"]["latent_image"] == json::array({"cat", 0}));
  CHECK(server->graph["sigmas2"]["inputs"]["denoise"] == 0.4);
  CHECK(server->graph["dec"]["inputs"]["samples"] == json::array({"sample2", 0}));
  CHECK(server->graph["adec"]["inputs"]["samples"] == json::array({"sample2", 0}));

  // A voice makes it a reference-to-video step, the start picture its first reference.
  json voiced = base;
  voiced["voice"] = (dir / "voice.wav").string();
  voiced["start_image"] = (dir / "start.jpg").string();
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}}, voiced)));
  CHECK(server->graph["cond"]["class_type"] == "MiniMaxH3ReferenceToVideo");
  CHECK(server->graph["cond"]["inputs"]["ref_audios.ref_audio_0"] == json::array({"voice", 0}));
  // the start picture is the clip's real first frame (anchored at frame 0), not a loose reference; the sampler follows that guide
  CHECK_FALSE(server->graph["cond"]["inputs"].contains("ref_images.ref_image_0"));
  CHECK(server->graph["start_guide"]["class_type"] == "MiniMaxH3AddGuide");
  CHECK(server->graph["start_guide"]["inputs"]["image"] == json::array({"first", 0}));
  CHECK(server->graph["start_guide"]["inputs"]["frame_idx"] == 0);
  CHECK(server->graph["guider"]["inputs"]["conditioning"] == json::array({"start_guide", 0}));

  // Pictures to reproduce as they are (a product, a face): reference images of the same node, with or without a voice.
  json pictured = base;
  pictured["references"] = json::array({(dir / "start.jpg").string(), (dir / "start.jpg").string()});
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}}, pictured)));
  CHECK(server->graph["cond"]["class_type"] == "MiniMaxH3ReferenceToVideo");
  CHECK(server->graph["ref0"]["class_type"] == "LoadImage");
  CHECK(server->graph["cond"]["inputs"]["ref_images.ref_image_0"] == json::array({"ref0", 0}));
  CHECK(server->graph["cond"]["inputs"]["ref_images.ref_image_1"] == json::array({"ref1", 0}));
  CHECK_FALSE(server->graph["cond"]["inputs"].contains("ref_audios.ref_audio_0"));
  // With a start and an end picture (a moving shot, World Step 9): each a guide, the end at the last frame, chained.
  json ends = pictured;
  ends["start_image"] = (dir / "start.jpg").string();
  ends["end_image"] = (dir / "start.jpg").string();
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}}, ends)));
  CHECK(server->graph["end_guide"]["class_type"] == "MiniMaxH3AddGuide");
  CHECK(server->graph["end_guide"]["inputs"]["frame_idx"] == -1);
  CHECK(server->graph["end_guide"]["inputs"]["image"] == json::array({"last", 0}));
  CHECK(server->graph["end_guide"]["inputs"]["positive"] == json::array({"start_guide", 0}));
  CHECK(server->graph["guider"]["inputs"]["conditioning"] == json::array({"end_guide", 0}));

  // Two speakers: a voice sample for each, in the order they are given.
  json duet = base;
  duet["voice"] = json::array({(dir / "voice.wav").string(), (dir / "voice.wav").string()});
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}}, duet)));
  CHECK(server->graph["cond"]["inputs"]["ref_audios.ref_audio_0"] == json::array({"voice", 0}));
  CHECK(server->graph["cond"]["inputs"]["ref_audios.ref_audio_1"] == json::array({"voice1", 0}));
  CHECK(server->graph["voice1"]["class_type"] == "LoadAudio");

  // Sparse attention and the memory savers sit in the model chain, in front of both samplers.
  server->history_calls = 0;
  REQUIRE(comfy.run(request({{"steps", 8}, {"sparse_keep_percent", 10}, {"low_memory", "on"}, {"stage", "final"}}, base)));
  CHECK(server->graph["sparse"]["inputs"]["selection.keep_percent"] == 10);
  CHECK(server->graph["lora"]["inputs"]["model"] == json::array({"lowvram", 0}));
  CHECK(server->graph["sigmas"]["inputs"]["model"] == json::array({"sparse", 0}));
  CHECK(server->graph["sigmas2"]["inputs"]["model"] == json::array({"sparse", 0}));
  std::error_code ec;
  fs::remove_all(dir, ec);
}
