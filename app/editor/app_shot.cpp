// The Shot workspace (docs/plans/world-and-3d-workspace.md, Step 3c): a shot is a camera on a scene (atm_gen world.hpp). On the
// left the shots of each scene; in the middle the scene through the shot's camera, in the Sequence's frame shape (moving the view
// there moves the camera), or a free view with every shot's camera drawn as a wire frustum; on the right the shot's name, lens
// and camera. Every change is one of the engine's shot.* or scene.* Tools, so Undo takes it back.
#include "app_support.hpp"
#include <algorithm>
#include <utility>
#include <cmath>
#include <cstdio>
#include <imgui.h>
#include <imgui_internal.h>
#include "atm/base/profiler.hpp"
#include "atm/base/hash.hpp"
#include "atm/gen/world.hpp"
#include "uidriver.hpp"
#include "viewport.hpp"

namespace atm::editor {

namespace {

constexpr double kPiD = 3.14159265358979;

std::string mark_of(std::string name) {
  std::replace(name.begin(), name.end(), ' ', '_');
  return name;
}

std::vector<std::pair<std::string, const json *>> scenes_in_order(const json &doc) {
  std::vector<std::pair<std::string, const json *>> out;
  const json &scenes = object_in(doc, "scenes");
  const auto order = doc.is_object() ? doc.find("scene_order") : doc.end();
  if (doc.is_object() && order != doc.end() && order->is_array())
    for (const json &id : *order)
      if (id.is_string() && scenes.contains(id.get<std::string>()) && scenes[id.get<std::string>()].is_object())
        out.emplace_back(id.get<std::string>(), &scenes[id.get<std::string>()]);
  return out;
}

std::vector<std::pair<std::string, const json *>> shots_in_order(const json &scene) {
  std::vector<std::pair<std::string, const json *>> out;
  const json &shots = object_in(scene, "shots");
  const auto order = scene.find("shot_order");
  if (order != scene.end() && order->is_array())
    for (const json &id : *order)
      if (id.is_string() && shots.contains(id.get<std::string>()) && shots[id.get<std::string>()].is_object())
        out.emplace_back(id.get<std::string>(), &shots[id.get<std::string>()]);
  return out;
}

bool point_of(const json &camera, const char *key, float out[3]) {
  const json v = camera.value(key, json());
  if (!v.is_array() || v.size() != 3)
    return false;
  for (size_t i = 0; i < 3; ++i) {
    if (!v[i].is_number())
      return false;
    out[i] = v[i].get<float>();
  }
  return true;
}

double r3(double v) { return std::round(v * 1000.0) / 1000.0; }

void eye_of(const Orbit &o, float position[3], float target[3]) {
  const float cp = std::cos(o.pitch), sp = std::sin(o.pitch);
  position[0] = o.target[0] + o.distance * cp * std::sin(o.yaw);
  position[1] = o.target[1] + o.distance * sp;
  position[2] = o.target[2] + o.distance * cp * std::cos(o.yaw);
  for (int i = 0; i < 3; ++i)
    target[i] = o.target[i];
}

} // namespace

float App::shot_fov_y(double lens_mm) const {
  const double aspect = double(std::max(1, canvas_w_)) / double(std::max(1, canvas_h_));
  return float(atm::gen::lens_fov_y(lens_mm, aspect)); // as shot.render sees it
}

void App::draw_shot_workspace() {
  ATM_PROFILE_SCOPE("ui.shot");
  const json &scenes = object_in(doc_, "scenes");
  // The selection follows the project (an Undo, another session): a shot that is gone is let go of; with none, the first.
  if (!selected_shot_.empty() && !object_in(object_in(scenes, shot_scene_.c_str()), "shots").contains(selected_shot_)) {
    selected_shot_.clear();
    shot_scene_.clear();
  }
  if (selected_shot_.empty())
    for (const auto &[sid, scene] : scenes_in_order(doc_))
      if (const auto shots = shots_in_order(*scene); !shots.empty()) {
        shot_select(sid, shots.front().first);
        break;
      }
  if (!shot_scene_.empty() && world_scene_ != shot_scene_)
    world_open_scene(shot_scene_); // the open scene is the same in World
  if (!selected_placement_.empty() && !object_in(object_in(scenes, shot_scene_.c_str()), "placements").contains(selected_placement_))
    selected_placement_.clear();

  shot_dock_ = ImHashStr("attome.workspace.shot.1");
  ImGui::DockSpaceOverViewport(shot_dock_, ImGui::GetMainViewport());
  if (!shot_layout_done_)
    build_layout_shot(shot_dock_);
  draw_shots_panel();
  draw_shot_view();
  draw_shot_properties();
  draw_agent("Agent##shot", "Shot");
}

void App::build_layout_shot(unsigned dock_id, bool force) {
  shot_layout_done_ = true;
  if (!force && ImGui::DockBuilderGetNode(dock_id) && ImGui::DockBuilderGetNode(dock_id)->IsSplitNode())
    return; // a saved layout was loaded
  ImGui::DockBuilderRemoveNode(dock_id);
  ImGui::DockBuilderAddNode(dock_id, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dock_id, ImGui::GetMainViewport()->WorkSize);
  const float width = std::max(1.0f, ImGui::GetMainViewport()->WorkSize.x);
  const float left_share = std::clamp(0.18f * 1600.0f / width, 0.16f, 0.30f);
  const float right_share = std::clamp(0.22f * 1600.0f * (1.0f - 0.18f) / (width * (1.0f - left_share)), 0.20f, 0.38f);
  ImGuiID left = 0, rest = 0, right = 0, center = 0;
  ImGui::DockBuilderSplitNode(dock_id, ImGuiDir_Left, left_share, &left, &rest);
  ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, right_share, &right, &center);
  ImGui::DockBuilderDockWindow("Shots", left);
  ImGui::DockBuilderDockWindow("Camera", center);
  ImGui::DockBuilderDockWindow("Shot", right);
  ImGui::DockBuilderFinish(dock_id);
  for (const ImGuiID id : {left, center, right}) // one window in each: they draw their own header
    if (ImGuiDockNode *node = ImGui::DockBuilderGetNode(id))
      node->SetLocalFlags(node->LocalFlags | ImGuiDockNodeFlags_HiddenTabBar);
}

void App::shot_select(const std::string &scene, const std::string &shot) {
  if (shot_scene_ != scene)
    shot_needs_frame_ = true;
  if (selected_shot_ != shot) {
    shot_flying_ = false;
    shot_lens_active_ = shot_cam_active_ = shot_name_active_ = false;
    shot_cam_end_ = false;
    shot_move_t_ = 0.0f;
    shot_move_play_from_ = -1.0;
  }
  shot_scene_ = scene;
  selected_shot_ = shot;
}

void App::shot_new(const std::string &scene) {
  json made;
  if (!rpc("shot.create", {{"project", project_path_}, {"scene", scene}}, made))
    return;
  refresh();
  shot_select(scene, made.value("id", std::string()));
  shot_camera_view_ = true;
  say("Added \"" + made.value("name", std::string()) + "\". Move the view to frame it: it is the shot's camera.", false, true);
}

// The camera the fields and the handle edit: the start, or the end of a camera that moves when End is chosen.
json App::shot_camera_edited(const json &shot) const {
  return atm::gen::camera_at(shot, shot_cam_end_ && atm::gen::camera_moves(shot) ? 1.0 : 0.0);
}

void App::shot_set_camera(json camera) {
  if (selected_shot_.empty())
    return;
  const json &shot = object_in(object_in(object_in(object_in(doc_, "scenes"), shot_scene_.c_str()), "shots"), selected_shot_.c_str());
  const bool end = shot_cam_end_ && atm::gen::camera_moves(shot);
  shot_move_t_ = end ? 1.0f : 0.0f; // the view shows the end that is edited
  shot_move_play_from_ = -1.0;
  json done;
  if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {end ? "camera_end" : "camera", std::move(camera)}}, done))
    refresh();
}

void App::shot_camera_from_view() {
  float position[3], target[3];
  if (view_owner_ == 1 && scene_view_)
    scene_view_->eye(position, target);
  else if (has_orbit_[1])
    eye_of(orbits_[1], position, target);
  else
    return;
  shot_set_camera({{"position", {r3(position[0]), r3(position[1]), r3(position[2])}}, {"target", {r3(target[0]), r3(target[1]), r3(target[2])}}});
  say("The shot's camera is where the free view was.", false, true);
}

std::string App::shot_guides_stamp(const json &scene, const json &shot) const {
  json what = {shot.value("camera", json::object()), scene.value("placements", json::object()), scene.value("set", json()), canvas_w_, canvas_h_};
  const json &cast = object_in(doc_, "cast"); // a model or its size changed in the cast
  for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p)
    what.push_back(object_in(cast, p->value("entry", std::string()).c_str()).value("model", json()));
  return what.dump();
}

void App::shot_render_guides() {
  if (selected_shot_.empty())
    return;
  const json &scene = object_in(object_in(doc_, "scenes"), shot_scene_.c_str());
  const json &shot = object_in(object_in(scene, "shots"), selected_shot_.c_str());
  json made;
  if (!rpc("shot.render", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}}, made))
    return;
  for (const char *key : {"colour", "depth", "areas"}) { // the files are written over: read them again
    const std::string path = made.value(key, std::string());
    thumbs_.forget(path);
    if (const auto tex = thumb_tex_.find(Thumbs::large_key(path)); tex != thumb_tex_.end()) {
      if (tex->second)
        SDL_DestroyTexture(tex->second);
      thumb_tex_.erase(tex);
    }
  }
  shot_guides_[selected_shot_] = {made, shot_guides_stamp(scene, shot)};
  int seen = 0, total = 0;
  for (const json &p : made.value("placements", json::array())) {
    ++total;
    seen += p.value("in_frame", false) ? 1 : 0;
  }
  say("Drew the guides of \"" + shot.value("name", selected_shot_) + "\": " + std::to_string(seen) + " of " + std::to_string(total) +
          " placed in the frame.",
      false, false);
}

// The selected shot, by copies of its ids and name (refresh() replaces doc_).
static std::string shot_name_in(const json &doc, const std::string &scene, const std::string &shot) {
  return object_in(object_in(object_in(object_in(doc, "scenes"), scene.c_str()), "shots"), shot.c_str()).value("name", shot);
}

// shot.frame and shot.sound are jobs: the picture or the sound is made beside the engine, the shot gets it when the job is done.
void App::shot_start_job(const char *tool, json params, const std::string &what) {
  json started;
  shot_job_state_ = json::object();
  if (!rpc(tool, params, started))
    return;
  if (started.value("job_id", json()).is_string()) {
    shot_job_ = started["job_id"].get<std::string>();
    shot_job_kind_ = tool;
    shot_job_shot_ = selected_shot_;
    shot_job_state_ = {{"state", "running"}, {"detail", what}};
    next_shot_job_poll_ = 0.0;
  }
}

void App::poll_shot_job(double now) {
  if (shot_job_.empty() || now < next_shot_job_poll_)
    return;
  next_shot_job_poll_ = now + 0.25;
  json job;
  RpcError error;
  if (!client_.call("jobs.get", {{"job_id", shot_job_}}, job, error)) {
    shot_job_.clear();
    return;
  }
  shot_job_state_ = std::move(job);
  const std::string state = shot_job_state_.value("state", std::string());
  if (state == "running")
    return;
  shot_job_.clear();
  refresh(); // the shot has its frame or its sound now
  if (state == "done" && shot_job_kind_ == "shot.frame") {
    const std::string path = shot_job_state_.value("result", json::object()).value("frame", json::object()).value("path", std::string());
    thumbs_.request_large(path);
  } else if (state == "done") {
    say("Made the sound of \"" + shot_name_in(doc_, shot_scene_, shot_job_shot_) + "\" and put it under its clip.", false, false);
  }
}

void App::shot_make_frame() {
  if (selected_shot_.empty())
    return;
  json params = {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}};
  const json &shot = object_in(object_in(object_in(object_in(doc_, "scenes"), shot_scene_.c_str()), "shots"), selected_shot_.c_str());
  if (shot.value("frame", json()).is_object()) // another one: a new seed
    params["seed"] = int64_t(std::hash<std::string>{}(selected_shot_ + std::to_string(clock_)) % 2000000000);
  shot_start_job("shot.frame", std::move(params), "Making the first frame");
}

void App::shot_make_sound() {
  if (selected_shot_.empty())
    return;
  shot_start_job("shot.sound", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}}, "Making the sound");
}

void App::shot_generate(bool keyframes_only) {
  if (selected_shot_.empty())
    return;
  const std::string name = shot_name_in(doc_, shot_scene_, selected_shot_);
  json params = {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}};
  if (!shot_model_.empty())
    params["model"] = shot_model_;
  if (shot_keyframes_on_ || keyframes_only)
    params["keyframes"] = "auto";
  if (keyframes_only) { // another keyframe, without the video yet
    params["new_keyframes"] = true;
    params["run"] = false;
  }
  json made;
  gen_job_state_ = json::object();
  if (!rpc("shot.generate", params, made))
    return;
  refresh();
  if (keyframes_only) {
    say("Made another picture of the moment behind the table for \"" + name + "\". Make the video to use it.", false, false);
    return;
  }
  const json job = made.value("job", json::object());
  if (job.value("job_id", json()).is_string()) {
    gen_job_ = job["job_id"].get<std::string>();
    gen_job_state_ = {{"state", "running"}, {"progress", 0.0}};
    next_gen_job_poll_ = 0.0;
  }
  say("The video of \"" + name + "\" is being made from its first frame.", false, false);
}

// A picture as wide as the panel, in the Sequence's shape.
void App::draw_shot_picture(const std::string &path, const char *mark, const char *tip) {
  thumbs_.request_large(path);
  const float w = ImGui::GetContentRegionAvail().x, h = w * float(std::max(1, canvas_h_)) / float(std::max(1, canvas_w_));
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(mark, ImVec2(w, h));
  ui_mark(mark);
  if (const auto tex = thumb_tex_.find(Thumbs::large_key(path)); tex != thumb_tex_.end() && tex->second)
    draw_texture(ImGui::GetWindowDrawList(), tex->second, at, ImVec2(at.x + w, at.y + h), false, 4.0f);
  else
    ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + w, at.y + h), hex(look::raised), 4.0f);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", tip);
}

// The video of the selected shot in two steps: what happens (its prompt) and its sound, then 1. the first frame (made again until
// it is right), 2. the video that starts on it; the clip made from it, and its made sound.
void App::draw_shot_video(const json &scene, const json &shot) {
  ImGui::PushFont(g_fonts.bold, 13.0f);
  ImGui::TextUnformatted("Video");
  ImGui::PopFont();
  ImGui::TextColored(hexv(look::fg3), "What happens in the shot");
  if (!shot_prompt_active_)
    std::snprintf(shot_prompt_text_, sizeof shot_prompt_text_, "%s", shot.value("prompt", std::string()).c_str());
  ImGui::InputTextMultiline("##shot_prompt", shot_prompt_text_, sizeof shot_prompt_text_, ImVec2(-1.0f, 84.0f), ImGuiInputTextFlags_WordWrap);
  ui_mark("field:shot_prompt");
  shot_prompt_active_ = ImGui::IsItemActive();
  const std::string words = shot_prompt_text_;
  if (ImGui::IsItemDeactivatedAfterEdit())
    commit_edit([this, words, id = selected_shot_, sc = shot_scene_] {
      json done;
      if (rpc("shot.update", {{"project", project_path_}, {"shot", id}, {"scene", sc}, {"prompt", words}}, done))
        refresh();
    });

  // Its sound: the video model's own muted (a shot without lines), kept, or made from the picture.
  static const char *kSounds[][3] = {{"none", "No sound of its own", "The video model's own sound is muted: it often has made-up words in a shot without lines."},
                                     {"model", "The video model's sound", "Kept as the model made it (with any words it made up)."},
                                     {"made", "Made from the picture", "After the video: the sound of what happens in it (HunyuanVideo-Foley), with no voices, under the clip."}};
  const std::string sound = shot.value("sound", json("none")).is_string() ? shot.value("sound", std::string("none")) : "none";
  ImGui::TextColored(hexv(look::fg3), "Sound");
  ImGui::SetNextItemWidth(-1.0f);
  const char *shown_sound = kSounds[0][1];
  for (const auto &o : kSounds)
    if (sound == o[0])
      shown_sound = o[1];
  if (ImGui::BeginCombo("##shot_sound", shown_sound)) {
    for (const auto &o : kSounds) {
      if (ImGui::Selectable(o[1], sound == o[0]) && sound != o[0])
        pending_ = [this, v = std::string(o[0])] {
          json done;
          if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {"sound", v}}, done))
            refresh();
        };
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", o[2]);
      ui_mark(std::string("shot_sound:") + o[0]);
    }
    ImGui::EndCombo();
  }
  ui_mark("field:shot_sound");

  // The video models that start from a picture and are ready here.
  if (!gen_models_loaded_) {
    gen_models_loaded_ = true;
    json listed;
    if (rpc("gen.models", json::object(), listed))
      gen_models_ = listed.value("models", json::array());
  }
  std::vector<std::pair<std::string, std::string>> models; // id, title
  for (const json &m : gen_models_) {
    const json accepts = m.value("accepts", json::array());
    if (m.value("clip_type", std::string()) == "video" && m.value("ready", false) &&
        std::find(accepts.begin(), accepts.end(), "start_image") != accepts.end())
      models.emplace_back(m.value("id", std::string()), m.value("title", m.value("id", std::string())));
  }
  ImGui::TextColored(hexv(look::fg3), "Video model");
  ImGui::SetNextItemWidth(-1.0f);
  std::string shown = "Automatic (the cast's pictures when it can)";
  for (const auto &[id, title] : models)
    if (id == shot_model_)
      shown = title;
  if (ImGui::BeginCombo("##shot_model", shown.c_str())) {
    if (ImGui::Selectable("Automatic (the cast's pictures when it can)", shot_model_.empty()))
      shot_model_.clear();
    ui_mark("shot_model:automatic");
    for (const auto &[id, title] : models) {
      if (ImGui::Selectable(title.c_str(), id == shot_model_))
        shot_model_ = id;
      ui_mark("shot_model:" + id);
    }
    ImGui::EndCombo();
  }
  ui_mark("field:shot_model");

  // 1. The first frame.
  const std::string layout_now = blake3_hex(atm::gen::shot_layout(scene, shot, object_in(doc_, "cast")));
  const json frame = shot.value("frame", json());
  const std::string frame_path = frame.is_object() ? frame.value("path", std::string()) : std::string();
  const bool frame_current = !frame_path.empty() && frame.value("layout", std::string()) == layout_now;
  const bool frame_running = !shot_job_.empty() && shot_job_kind_ == "shot.frame" && shot_job_shot_ == selected_shot_;
  const bool sound_running = !shot_job_.empty() && shot_job_kind_ == "shot.sound" && shot_job_shot_ == selected_shot_;
  const bool has_words = !words.empty();
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  ImGui::TextColored(hexv(look::fg2), "1. The first frame");
  if (soft_button("shot_make_frame", frame_path.empty() ? "Make the first frame" : "Another first frame", ImVec2(0.0f, 30.0f),
                  has_words && shot_job_.empty(), frame_path.empty()))
    pending_ = [this] { shot_make_frame(); };
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", has_words ? "Draw the guides and make the picture the video starts on, from the shot's camera and blocking "
                                        "(a few seconds). Make others until it is right: the video keeps whatever it shows."
                                      : "Write what happens in the shot first.");
  if (frame_running) {
    ImGui::SameLine();
    ImGui::TextColored(hexv(look::fg3), "Making it...");
  } else if (shot_job_kind_ == "shot.frame" && shot_job_shot_ == selected_shot_ && shot_job_state_.value("state", std::string()) == "failed") {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::blocked), "%s", shot_job_state_.value("error", json::object()).value("message", std::string("The picture could not be made.")).c_str());
    ImGui::PopTextWrapPos();
  }
  if (!frame_path.empty()) {
    draw_shot_picture(frame_path, "shot_first_frame", "The first frame the video starts on");
    if (frame_current)
      ImGui::TextColored(hexv(look::fg3), "Made from the shot as it is now.");
    else
      ImGui::TextColored(hexv(look::accent2), "The shot has changed since: make another.");
    // What the checks found in it (Step 14c): the guide's grey left in, or the layout gone; "Another first frame" above makes one more.
    const json checks = frame.value("checks", json::object());
    ImGui::PushTextWrapPos(0.0f);
    for (const json &problem : checks.value("problems", json::array())) {
      ImGui::TextColored(hexv(look::accent2), "%s", problem.get<std::string>().c_str());
      ui_mark("shot_frame_problem");
    }
    if (frame.contains("tried"))
      ImGui::TextColored(hexv(look::fg3), "Made %zu times: this is the one with the fewest problems (the others are kept beside it).",
                         frame["tried"].size());
    ImGui::PopTextWrapPos();
  }

  // 2. The video.
  const std::string clip_id = shot.value("clip", json()).is_string() ? shot["clip"].get<std::string>() : std::string();
  const json *clip = clip_id.empty() ? nullptr : clip_json(clip_id);
  const bool running = !gen_job_.empty();
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  ImGui::TextColored(hexv(look::fg2), "2. The video");
  // Keyframes (World Step 15): when someone walks behind a thing, a picture of that moment made from the first frame, shown to the
  // video model there. A trial, off unless ticked (FILM_LAB 68).
  const json cast_now = object_in(doc_, "cast");
  const json behind = atm::gen::keyframe_times(scene, shot, cast_now, atm::gen::shot_seconds(scene, shot));
  if (!behind.empty()) {
    const std::string thing = behind[0].value("words", std::string());
    ImGui::Checkbox("Show the video the moment behind the thing##shot_keyframes", &shot_keyframes_on_);
    ui_mark("field:shot_keyframes");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", ("Words alone are not followed here (" + thing + "). Ticked, a picture of that moment is made from the first frame "
                               "and the video is shown it at that time. A trial: she gets behind more often, but the video may jump or show her twice.").c_str());
    const json kept = shot.value("keyframes", json::array());
    if (shot_keyframes_on_ && kept.is_array())
      for (size_t i = 0; i < kept.size(); ++i) {
        const json &k = kept[i];
        ImGui::PushTextWrapPos(0.0f);
        char at[64];
        std::snprintf(at, sizeof at, k.value("lead", false) ? "On the way, at %.1f s: " : "At %.1f s: ", k.value("seconds", 0.0));
        ImGui::TextColored(hexv(look::fg3), "%s%s", at, k.value("words", std::string()).c_str());
        if (k.value("lead", false))
          ui_mark("shot_keyframe_lead");
        if (k.value("dropped", false)) // why (Step 16b): it changed the room, she is not in it, or she would be there twice
          ImGui::TextColored(hexv(look::accent2), "Not used: %s.", k.value("dropped_why", std::string("it changed the room, or does not show her")).c_str());
        ImGui::PopTextWrapPos();
        ImGui::PushID(int(i));
        ImGui::BeginGroup();
        const float avail = ImGui::GetContentRegionAvail().x;
        ImGui::PushItemWidth(avail * 0.5f);
        ImGui::BeginChild("##key", ImVec2(avail * 0.5f, avail * 0.5f * float(std::max(1, canvas_h_)) / float(std::max(1, canvas_w_)) + 2.0f), false,
                          ImGuiWindowFlags_NoScrollbar);
        draw_shot_picture(k.value("path", std::string()), "shot_keyframe", "The moment behind the thing, made from the first frame");
        ImGui::EndChild();
        ImGui::PopItemWidth();
        ImGui::EndGroup();
        ImGui::PopID();
      }
    if (shot_keyframes_on_) {
      if (soft_button("shot_make_keyframe", kept.empty() ? "Make the keyframe" : "Another keyframe", ImVec2(0.0f, 28.0f), frame_current && !running && !frame_running))
        pending_ = [this] { shot_generate(true); };
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", "Make the picture of that moment again (a few seconds), to look at it before the video.");
    }
  }
  if (soft_button("shot_make_video", clip ? "Make the video again" : "Make the video", ImVec2(0.0f, 30.0f),
                  frame_current && !running && !frame_running, !frame_path.empty()))
    pending_ = [this] { shot_generate(); };
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("%s", frame_current ? "The video that starts on this first frame, with the cast's pictures. Again: another take of the same clip; the earlier ones stay."
                                          : "Make the first frame first (for the shot as it is now).");
  if (running) {
    ImGui::ProgressBar(float(gen_job_state_.value("progress", 0.0)), ImVec2(-1.0f, 6.0f), "");
    ImGui::TextColored(hexv(look::fg3), "%s", gen_job_state_.value("detail", std::string("Starting")).c_str());
  } else if (gen_job_state_.value("state", std::string()) == "failed") {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::blocked), "%s", gen_job_state_.value("error", json::object()).value("message", std::string("The video could not be made.")).c_str());
    ImGui::PopTextWrapPos();
  }
  if (!clip)
    return;
  const json media = clip->value("media_ref", json::object());
  const size_t takes = media.value("takes", json::object()).size();
  ImGui::TextColored(hexv(look::fg2), "%s: %zu take%s", clip->value("name", clip_id).c_str(), takes, takes == 1 ? "" : "s");
  const std::string made_from = media.value("shot", json::object()).value("layout", std::string());
  if (!made_from.empty() && made_from != layout_now)
    ImGui::TextColored(hexv(look::accent2), "The shot has changed since its video was made.");
  if (soft_button("shot_show_clip", "Show in the timeline", ImVec2(0.0f, 28.0f)))
    pending_ = [this, clip_id] {
      ws_ = Workspace::Edit;
      select_clips({clip_id}, false);
      if (const ClipUi *c = find_clip(clip_id))
        seek(c->start);
    };

  // Its made sound.
  if (sound != "made" || takes == 0)
    return;
  const bool has_sound = shot.value("sound_clip", json()).is_string() && clip_json(shot["sound_clip"].get<std::string>());
  if (soft_button("shot_make_sound", has_sound ? "Make its sound again" : "Make its sound", ImVec2(0.0f, 28.0f), shot_job_.empty()))
    pending_ = [this] { shot_make_sound(); };
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The sound of what happens in the selected take, with no voices (HunyuanVideo-Foley in ComfyUI, about a minute), "
                      "under the clip at the level of a place's air. Again: it replaces the one on the timeline.");
  if (sound_running) {
    ImGui::SameLine();
    ImGui::TextColored(hexv(look::fg3), "Making it (about a minute)...");
  } else if (shot_job_kind_ == "shot.sound" && shot_job_shot_ == selected_shot_ && shot_job_state_.value("state", std::string()) == "failed") {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::blocked), "%s", shot_job_state_.value("error", json::object()).value("message", std::string("The sound could not be made.")).c_str());
    ImGui::PopTextWrapPos();
  } else if (has_sound) {
    ImGui::TextColored(hexv(look::fg3), "Its sound is under the clip on the timeline.");
  }
}

// The guides of the selected shot: the button that draws them, the colour and depth pictures, who is in the frame.
void App::draw_shot_guides(const json &scene, const json &shot) {
  ImGui::PushFont(g_fonts.bold, 13.0f);
  ImGui::TextUnformatted("Guides");
  ImGui::PopFont();
  const auto found = shot_guides_.find(selected_shot_);
  const bool have = found != shot_guides_.end();
  const bool stale = have && found->second.stamp != shot_guides_stamp(scene, shot);
  if (soft_button("shot_render_guides", have ? "Draw the guides again" : "Draw the guides", ImVec2(0.0f, 28.0f), true, !have || stale))
    pending_ = [this] { shot_render_guides(); };
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Draw what this shot's camera sees: the colours, the depth and where each placed entry is. A first frame is made from these.");
  if (!have) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::fg3), "The pictures a first frame and the video are made from, drawn from the shot's camera.");
    ImGui::PopTextWrapPos();
    return;
  }
  if (stale)
    ImGui::TextColored(hexv(look::accent2), "The shot has changed since: draw them again.");
  const json &g = found->second.result;
  const float w = ImGui::GetContentRegionAvail().x, gap = 6.0f, each = (w - 2.0f * gap) / 3.0f;
  const float h = each * float(g.value("height", 9)) / float(std::max(1, g.value("width", 16)));
  const auto picture = [&](const char *key, const char *mark, const char *label) {
    const std::string path = g.value(key, std::string());
    thumbs_.request_large(path);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(mark, ImVec2(each, h + 18.0f));
    ui_mark(std::string("shot_guide:") + key);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (const auto tex = thumb_tex_.find(Thumbs::large_key(path)); tex != thumb_tex_.end() && tex->second)
      draw_texture(dl, tex->second, at, ImVec2(at.x + each, at.y + h), false, 4.0f);
    else
      dl->AddRectFilled(at, ImVec2(at.x + each, at.y + h), hex(look::raised), 4.0f);
    dl->AddText(ImVec2(at.x, at.y + h + 3.0f), hex(look::fg3), label);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", path.c_str());
  };
  picture("colour", "##guide_colour", "Colour");
  ImGui::SameLine(0.0f, gap);
  picture("depth", "##guide_depth", "Depth");
  ImGui::SameLine(0.0f, gap);
  picture("areas", "##guide_areas", "What may change");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("How much each part of the first frame may change from the guide: dark (the people and things) stays where it is, "
                      "grey (the floor, the walls) keeps its shape, white (the sky) is painted.");
  // Nothing behind them (Step 14b): the first frame decides the room; a place of the cast as the scene's set holds it.
  for (const json &warn : g.value("warnings", json::array())) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::accent2), "%s", warn.get<std::string>().c_str());
    ImGui::PopTextWrapPos();
    ui_mark("shot_guides_warning");
  }
  if (g.contains("warnings")) {
    const json &cast = object_in(doc_, "cast");
    std::vector<std::pair<std::string, std::string>> places;
    for (auto it = cast.begin(); it != cast.end(); ++it)
      if (it->is_object() && it->value("kind", std::string()) == "location")
        places.emplace_back(it.key(), it->value("name", it.key()));
    if (places.empty()) {
      ImGui::TextColored(hexv(look::fg3), "The cast has no place yet: add one in Cast (a location, with a room's stand-in).");
    } else {
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::BeginCombo("##shot_add_place", "Add a place to the scene")) {
        for (const auto &[id, name] : places) {
          if (ImGui::Selectable(name.c_str()))
            pending_ = [this, id = id] {
              json done;
              if (rpc("scene.update", {{"project", project_path_}, {"scene", shot_scene_}, {"set", id}}, done)) {
                refresh();
                shot_render_guides();
              }
            };
          ui_mark("shot_add_place:" + name);
        }
        ImGui::EndCombo();
      }
      ui_mark("field:shot_add_place");
    }
  }
  for (const json &p : g.value("placements", json::array())) {
    char line[160];
    if (p.contains("not_drawn"))
      std::snprintf(line, sizeof line, "%s: not drawn (%s)", p.value("name", std::string()).c_str(), p.value("not_drawn", std::string()).c_str());
    else if (!p.value("in_frame", false))
      std::snprintf(line, sizeof line, "%s: not in the frame", p.value("name", std::string()).c_str());
    else
      std::snprintf(line, sizeof line, "%s: %.0f%% of the frame, %.1f m%s", p.value("name", std::string()).c_str(), p.value("covers", 0.0) * 100.0,
                    p.value("distance_m", 0.0), p.value("cut_by_edge", false) ? ", cut by the edge" : "");
    ImGui::TextColored(hexv(p.value("in_frame", false) ? look::fg2 : look::fg3), "%s", line);
  }
}

// ---- the Shots panel: each scene and its shots -------------------------------------------------------------------------------------

void App::draw_shots_panel() {
  ATM_PROFILE_SCOPE("ui.shots");
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::panel));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 12.0f));
  ImGui::Begin("Shots", nullptr, ImGuiWindowFlags_NoTitleBar);
  solo_panel();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  shots_focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  ImGui::PushFont(g_fonts.bold, 15.0f);
  ImGui::TextUnformatted("Shots");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0.0f, 4.0f));

  const auto scenes = scenes_in_order(doc_);
  if (scenes.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::fg3), "No scenes yet. A shot is a camera on a scene: make a scene in World and place the cast in it.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0.0f, 6.0f));
    if (soft_button("shot_open_world", "Open World", ImVec2(0.0f, 28.0f)))
      ws_ = Workspace::World;
    ImGui::End();
    return;
  }
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float row_w = ImGui::GetContentRegionAvail().x;
  std::string menu_shot, menu_scene;
  for (const auto &[sid, scene] : scenes) {
    const std::string name = scene->value("name", sid);
    ImGui::PushID(sid.c_str());
    // The scene's row: its name and a + that adds a shot to it.
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float h = 28.0f;
    ImGui::Dummy(ImVec2(std::max(1.0f, row_w - 30.0f), h));
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::InvisibleButton("##add", ImVec2(30.0f, h));
    ui_mark("button:shot_new:" + mark_of(name));
    const bool add_hot = ImGui::IsItemHovered();
    if (add_hot)
      ImGui::SetTooltip("Add a shot of %s", name.c_str());
    if (ImGui::IsItemClicked())
      pending_ = [this, sid] { shot_new(sid); };
    ImGui::PushFont(g_fonts.bold, 13.0f);
    const std::string title = ellipsize(name, row_w - 40.0f);
    dl->AddText(ImVec2(at.x + 4.0f, at.y + h * 0.5f - text_size(title.c_str()).y * 0.5f), hex(look::fg2), title.c_str());
    ImGui::PopFont();
    {
      const ImVec2 a(at.x + row_w - 26.0f, at.y + 3.0f), b(a.x + 22.0f, a.y + 22.0f);
      if (add_hot)
        dl->AddRectFilled(a, b, hex(look::raised), 6.0f);
      const std::string g = glyph(icon::add);
      ImGui::PushFont(g_fonts.ui, 13.0f);
      const ImVec2 gs = text_size(g.c_str());
      dl->AddText(ImVec2(a.x + (22.0f - gs.x) * 0.5f, a.y + (22.0f - gs.y) * 0.5f), hex(add_hot ? look::accent : look::fg3), g.c_str());
      ImGui::PopFont();
    }
    const auto shots = shots_in_order(*scene);
    for (const auto &[hid, shot] : shots) {
      const std::string label = shot->value("name", hid);
      ImGui::PushID(hid.c_str());
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float rh = 30.0f;
      ImGui::InvisibleButton("##row", ImVec2(std::max(1.0f, row_w), rh));
      ui_mark("shot:" + mark_of(name) + "/" + mark_of(label));
      const bool hot = ImGui::IsItemHovered(), selected = hid == selected_shot_;
      if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        shot_select(sid, hid);
        selected_placement_.clear();
        shot_camera_picked_ = !shot_camera_view_;
      }
      if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        menu_shot = hid;
        menu_scene = sid;
      }
      if (hot)
        ImGui::SetTooltip("%s. Click to look through its camera; right-click for more.", label.c_str());
      if (selected)
        dl->AddRectFilled(p, ImVec2(p.x + row_w, p.y + rh), hex(look::accent, 46), 6.0f);
      else if (hot)
        dl->AddRectFilled(p, ImVec2(p.x + row_w, p.y + rh), hex(look::raised, 150), 6.0f);
      const json camera = shot->value("camera", json::object());
      char lens[32];
      std::snprintf(lens, sizeof lens, "%.0f mm", camera.value("lens_mm", 35.0));
      ImGui::PushFont(g_fonts.ui, 14.0f);
      const std::string shown = ellipsize(label, row_w - 80.0f);
      dl->AddText(ImVec2(p.x + 18.0f, p.y + rh * 0.5f - text_size(shown.c_str()).y * 0.5f), hex(selected ? look::fg : look::fg2), shown.c_str());
      ImGui::PopFont();
      dl->AddText(ImVec2(p.x + row_w - text_size(lens).x - 10.0f, p.y + rh * 0.5f - text_size(lens).y * 0.5f), hex(look::fg3), lens);
      if (atm::gen::shot_moves(*scene, *shot)) { // a shot that moves (its camera, or people in it): an arrow before the lens
        const float ax = p.x + row_w - text_size(lens).x - 26.0f, ay = p.y + rh * 0.5f;
        dl->AddLine(ImVec2(ax - 6.0f, ay), ImVec2(ax + 5.0f, ay), hex(look::accent2), 1.5f);
        dl->AddTriangleFilled(ImVec2(ax + 8.0f, ay), ImVec2(ax + 3.0f, ay - 4.0f), ImVec2(ax + 3.0f, ay + 4.0f), hex(look::accent2));
        ui_mark("shot_moves:" + mark_of(name) + "/" + mark_of(label));
      }
      ImGui::PopID();
    }
    if (shots.empty()) {
      ImGui::Dummy(ImVec2(0.0f, 0.0f));
      ImGui::SameLine(18.0f);
      ImGui::TextColored(hexv(look::fg3), "No shots yet: + adds one");
    } else {
      ImGui::Dummy(ImVec2(0.0f, 2.0f));
      draw_scene_generate(sid, "scene_generate:" + mark_of(name));
    }
    ImGui::PopID();
    ImGui::Dummy(ImVec2(0.0f, 8.0f));
  }
  if (!menu_shot.empty())
    ImGui::OpenPopup("##shot_menu");
  if (ImGui::BeginPopup("##shot_menu")) {
    if (menu_item("Delete the shot", "Del") && !selected_shot_.empty())
      pending_ = [this] {
        json done;
        const std::string name = object_in(object_in(object_in(object_in(doc_, "scenes"), shot_scene_.c_str()), "shots"), selected_shot_.c_str()).value("name", selected_shot_);
        if (rpc("shot.delete", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}}, done)) {
          selected_shot_.clear();
          refresh();
          say("Took the shot \"" + name + "\" out. Ctrl+Z brings it back.", false, true);
        }
      };
    ImGui::EndPopup();
  }
  panel_hint("Each shot is a camera on its scene; every shot of a scene shows the same blocking. Click one to look through its camera.");
  ImGui::End();
}

// ---- the Camera: through the shot's camera, or a free view ----------------------------------------------------------------------------

void App::draw_shot_view() {
  ATM_PROFILE_SCOPE("ui.shot_view");
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::stage_b));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::Begin("Camera", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  solo_panel();
  shot_view_focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  const ImVec2 p0 = ImGui::GetCursorScreenPos(), avail = ImGui::GetContentRegionAvail();
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const json &cast = object_in(doc_, "cast");
  const json &scene = object_in(object_in(doc_, "scenes"), shot_scene_.c_str());
  const json &shot = object_in(object_in(scene, "shots"), selected_shot_.c_str());
  if (selected_shot_.empty() || shot.empty()) {
    const char *text = object_in(doc_, "scenes").empty() ? "Make a scene in World first: a shot is a camera on a scene."
                                                         : "Add a shot with + beside a scene in Shots.";
    const ImVec2 ts = text_size(text);
    dl->AddText(ImVec2(p0.x + (avail.x - ts.x) * 0.5f, p0.y + avail.y * 0.45f), hex(look::fg3), text);
    ImGui::Dummy(avail);
    ImGui::End();
    return;
  }
  const bool moves = atm::gen::camera_moves(shot) || atm::gen::camera_follows(shot); // a follow (Step 12) moves it too
  if (shot_move_play_from_ >= 0.0) { // Play: the move in five seconds, then back to the end that is edited
    const double t = (ImGui::GetTime() - shot_move_play_from_) / 5.0;
    shot_move_t_ = float(std::min(1.0, t));
    if (t >= 1.25) {
      shot_move_play_from_ = -1.0;
      shot_move_t_ = shot_cam_end_ ? 1.0f : 0.0f;
    }
  }
  const json camera = atm::gen::camera_at(scene, shot, moves ? shot_move_t_ : 0.0);
  const bool at_edited_end = !moves || shot_move_t_ == (shot_cam_end_ ? 1.0f : 0.0f);
  const double lens = shot_lens_active_ && at_edited_end ? double(shot_lens_edit_) : camera.value("lens_mm", 35.0);
  const float aspect = float(std::max(1, canvas_w_)) / float(std::max(1, canvas_h_));
  int without = 0;
  use_view(shot_camera_view_ ? 2 : 1);
  {
    // The people where the shot's point of the action has them (the slider); in the free view the other end of each walk, faint.
    std::vector<std::array<float, 6>> paths;
    scene_view_->set_items(scene_items(scene, without, atm::gen::action_time(shot, shot_move_t_), !shot_camera_view_, &paths));
    if (!shot_camera_view_ && moves) // the camera's path in the free view: its move or its follow, at its own height (Step 12)
      for (int i = 0; i < 16; ++i) {
        const json a = atm::gen::camera_at(scene, shot, i / 16.0)["position"], b = atm::gen::camera_at(scene, shot, (i + 1) / 16.0)["position"];
        paths.push_back({a[0].get<float>(), a[1].get<float>(), a[2].get<float>(), b[0].get<float>(), b[1].get<float>(), b[2].get<float>()});
      }
    scene_view_->set_paths(std::move(paths));
    // The line between the two who talk (Step 11): amber when the cut from the shot before crosses it.
    bool crossed = false;
    if (scene.value("lines", json()).is_array())
      for (const json &c : atm::gen::scene_cuts(scene, object_in(doc_, "cast"), aspect))
        crossed = crossed || (c.value("kind", std::string()) == "line" && c.value("after", std::string()) == selected_shot_);
    scene_view_->set_talk_lines(talk_lines(scene, atm::gen::action_time(shot, shot_move_t_)), crossed);
  }

  // In the camera view the picture has the frame's shape, with dark bars round it; the free view fills the panel.
  ImVec2 at = p0, size = avail;
  float position[3] = {0.0f, 1.6f, 6.0f}, target[3] = {0.0f, 1.2f, 0.0f};
  const bool have_camera = point_of(camera, "position", position) && point_of(camera, "target", target);
  if (shot_camera_view_) {
    if (avail.x / std::max(1.0f, avail.y) > aspect)
      size = ImVec2(avail.y * aspect, avail.y);
    else
      size = ImVec2(avail.x, avail.x / aspect);
    at = ImVec2(p0.x + (avail.x - size.x) * 0.5f, p0.y + (avail.y - size.y) * 0.5f);
    dl->AddRectFilled(p0, ImVec2(p0.x + avail.x, p0.y + avail.y), IM_COL32(6, 7, 10, 255));
    if (!shot_flying_ && have_camera)
      scene_view_->look_from(position, target, shot_fov_y(lens));
    else if (shot_flying_ || !have_camera) {
      Orbit o = scene_view_->orbit();
      o.fov_y = shot_fov_y(lens);
      scene_view_->set_orbit(o);
    }
    scene_view_->set_cameras({});
  } else {
    if (shot_needs_frame_) {
      scene_view_->reframe(true);
      shot_needs_frame_ = false;
    }
    std::vector<CameraMark> marks;
    for (const auto &[hid, s] : shots_in_order(scene)) {
      CameraMark m;
      m.id = hid;
      const bool mine = hid == selected_shot_;
      const json c = mine ? shot_camera_edited(*s) : s->value("camera", json::object());
      if (!point_of(c, "position", m.position) || !point_of(c, "target", m.target))
        continue;
      m.fov_y = shot_fov_y(mine ? (shot_lens_active_ ? double(shot_lens_edit_) : c.value("lens_mm", 35.0)) : c.value("lens_mm", 35.0));
      m.aspect = aspect;
      marks.push_back(m);
      if (mine && atm::gen::camera_moves(*s)) { // the other end of its move: a click on it edits that end
        CameraMark other;
        other.id = hid + (shot_cam_end_ ? "/start" : "/end");
        const json o = atm::gen::camera_at(*s, shot_cam_end_ ? 0.0 : 1.0);
        if (point_of(o, "position", other.position) && point_of(o, "target", other.target)) {
          other.fov_y = shot_fov_y(o.value("lens_mm", 35.0));
          other.aspect = aspect;
          marks.push_back(other);
        }
      }
    }
    scene_view_->set_cameras(std::move(marks));
  }
  const std::string selected = !selected_placement_.empty() ? selected_placement_ : (!shot_camera_view_ && shot_camera_picked_ ? selected_shot_ : std::string());
  const bool camera_selected = selected == selected_shot_ && !selected.empty();

  // The tools, over the picture: which view, Camera from view, and the handle's mode.
  const auto toolbar = [&] {
    float x = at.x + 12.0f;
    const auto tool = [&](const char *id, const char *label, bool on, const char *tip) {
      ImGui::SetCursorScreenPos(ImVec2(x, at.y + 12.0f));
      const float w = text_size(label).x + 24.0f;
      const bool hit = soft_button(id, label, ImVec2(w, 28.0f), true, on);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tip);
      x += w + 6.0f;
      return hit;
    };
    if (tool("shot_view_camera", "Camera", shot_camera_view_, "Look through the shot's camera: moving the view moves the camera"))
      shot_camera_view_ = true;
    if (tool("shot_view_free", "Free", !shot_camera_view_, "Look from anywhere: the shots' cameras are drawn; select one to move or turn it")) {
      shot_camera_view_ = false;
      shot_camera_picked_ = true;
    }
    if (!shot_camera_view_ && tool("shot_camera_from_view", "Camera from view", false, "Put the shot's camera where this view looks from"))
      pending_ = [this] { shot_camera_from_view(); };
    if (selected.empty())
      return;
    struct Mode {
      const char *id, *label;
      Handle mode;
    };
    std::vector<Mode> modes = {{"shot_move", "Move  W", Handle::Move}, {"shot_turn", "Turn  E", Handle::Turn}};
    if (!camera_selected)
      modes.push_back({"shot_scale", "Scale  R", Handle::Scale});
    float right = at.x + size.x - 12.0f;
    for (const Mode &m : modes)
      right -= text_size(m.label).x + 24.0f + 6.0f;
    for (const Mode &m : modes) {
      ImGui::SetCursorScreenPos(ImVec2(right, at.y + 12.0f));
      const float w = text_size(m.label).x + 24.0f;
      if (soft_button(m.id, m.label, ImVec2(w, 28.0f), true, scene_view_->handle() == m.mode))
        scene_view_->set_handle(m.mode);
      right += w + 6.0f;
    }
  };
  ImGui::SetCursorScreenPos(at);
  const SceneEvents ev = scene_view_->draw(renderer_, size, selected, toolbar);
  ui_mark("shot_view");
  if (ImVec2 h; scene_view_->handle_at(h) && h.x > at.x + 8.0f && h.y > at.y + 8.0f && h.x < at.x + size.x - 8.0f && h.y < at.y + size.y - 8.0f) {
    ImGui::SetCursorScreenPos(ImVec2(h.x - 5.0f, h.y - 5.0f));
    ImGui::Dummy(ImVec2(10.0f, 10.0f));
    ui_mark("shot_handle");
  }
  if (ImVec2 h; scene_view_->handle_arrow_at(h) && h.x > at.x + 8.0f && h.y > at.y + 8.0f && h.x < at.x + size.x - 8.0f && h.y < at.y + size.y - 8.0f) {
    ImGui::SetCursorScreenPos(ImVec2(h.x - 2.0f, h.y - 2.0f));
    ImGui::Dummy(ImVec2(4.0f, 4.0f));
    ui_mark("shot_handle_arrow");
  }

  // Words over the picture: the shot and its lens, the frame, what cannot be shown, how to move about.
  const auto note = [&](ImVec2 where, const std::string &text, uint32_t colour) {
    const ImVec2 ts = text_size(text.c_str());
    dl->AddRectFilled(ImVec2(where.x - 6.0f, where.y - 3.0f), ImVec2(where.x + ts.x + 6.0f, where.y + ts.y + 3.0f), IM_COL32(0, 0, 0, 150), 5.0f);
    dl->AddText(where, hex(colour), text.c_str());
    return ts.y + 10.0f;
  };
  float y = at.y + 52.0f;
  char line[200];
  std::snprintf(line, sizeof line, "%s   %.0f mm   %d x %d", shot.value("name", selected_shot_).c_str(), lens, canvas_w_, canvas_h_);
  y += note(ImVec2(at.x + 14.0f, y), line, look::fg);
  if (!scene_view_->error().empty())
    y += note(ImVec2(at.x + 14.0f, y), "3D cannot be drawn here: " + scene_view_->error(), look::blocked);
  else if (scene_view_->shown() == 0)
    y += note(ImVec2(at.x + 14.0f, y), without > 0 ? "What is placed in this scene has no 3D model yet." : "Nothing is placed in this scene yet: place the cast in World.",
              look::fg3);
  if (!selected_placement_.empty() && cast.contains(selected_entity_))
    y += note(ImVec2(at.x + 14.0f, y), cast[selected_entity_].value("name", selected_entity_), look::fg2);
  const std::string help = shot_camera_view_ ? "Drag: circle round what it looks at   Right-drag: move the camera   Wheel: nearer   Click: select"
                                             : "Drag: orbit   Right-drag: pan   Wheel: nearer   Click a camera or the cast to select it   W / E / R: the handle";
  note(ImVec2(at.x + 14.0f, at.y + size.y - text_size(help.c_str()).y - 12.0f), help, look::fg3);

  // The camera view moved the camera: saved when the mouse has rested a moment (one edit, not one for every step of a drag).
  const double now = ImGui::GetTime();
  if (shot_camera_view_ && ev.view_changed) {
    shot_flying_ = true;
    shot_flown_at_ = now;
  }
  if (shot_flying_ && !ImGui::IsAnyMouseDown() && now - shot_flown_at_ > 0.35) {
    float pos[3], tgt[3];
    scene_view_->eye(pos, tgt);
    shot_flying_ = false;
    shot_set_camera({{"position", {r3(pos[0]), r3(pos[1]), r3(pos[2])}}, {"target", {r3(tgt[0]), r3(tgt[1]), r3(tgt[2])}}});
  }

  if (ev.clicked) {
    const json &placements = object_in(scene, "placements");
    if (ev.picked.empty()) {
      selected_placement_.clear();
      shot_camera_picked_ = false;
      if (!selected_entity_.empty()) {
        cast_editing_ = false;
        selected_entity_.clear();
        clear_pick();
      }
    } else if (placements.contains(ev.picked) || (ev.picked.size() > 2 && ev.picked.ends_with("/~"))) { // a placement, or its walk's other end
      place_pick(scene, ev.picked);
      shot_camera_picked_ = false;
    } else { // a camera, or the other end of the selected one's move
      const size_t slash = ev.picked.find('/');
      shot_select(shot_scene_, ev.picked.substr(0, slash));
      if (slash != std::string::npos) {
        shot_cam_end_ = ev.picked.substr(slash + 1) == "end";
        shot_move_t_ = shot_cam_end_ ? 1.0f : 0.0f;
      }
      selected_placement_.clear();
      shot_camera_picked_ = true;
    }
  }
  if (!ev.scaled.empty() && ev.scaled == selected_placement_)
    cast_set_model({{"scale", std::round(double(ev.new_scale) * 1000.0) / 1000.0}});
  if (!ev.moved.empty() && ev.moved == selected_placement_) {
    place_moved(scene, ev.moved, ev.new_position, ev.new_turn); // its start, or its end when End is chosen
  } else if (!ev.moved.empty() && ev.moved == selected_shot_ && have_camera) {
    // Moved: the target goes with it. Turned: it looks another way around up, as high or low as before, as far.
    const float fx = target[0] - position[0], fy = target[1] - position[1], fz = target[2] - position[2];
    const float d = std::max(1e-4f, std::sqrt(fx * fx + fy * fy + fz * fz));
    const float pitch = std::asin(std::clamp(fy / d, -1.0f, 1.0f)), yaw = ev.new_turn * float(kPiD) / 180.0f;
    const float nx = ev.new_position[0] + d * std::cos(pitch) * std::sin(yaw), ny = ev.new_position[1] + d * std::sin(pitch),
                nz = ev.new_position[2] + d * std::cos(pitch) * std::cos(yaw);
    shot_set_camera({{"position", {r3(ev.new_position[0]), r3(ev.new_position[1]), r3(ev.new_position[2])}}, {"target", {r3(nx), r3(ny), r3(nz)}}});
  }
  ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + avail.y));
  ImGui::Dummy(ImVec2(0.0f, 0.0f));
  ImGui::End();
}

// A camera that moves: Add a move, or Start / End (which one the fields and the handle edit), No move, the move in words, and a slider
// and Play that show the move in the camera view.
void App::draw_shot_move(const json &scene, const json &shot) {
  const bool acts = atm::gen::action_moves(scene, shot);
  draw_shot_follow(scene, shot);
  if (atm::gen::camera_follows(shot)) { // a camera that follows has no end of its own: the follow's words, then the slider
    if (!acts)
      return;
  } else if (!atm::gen::camera_moves(shot)) {
    if (soft_button("shot_move_add", "Add a move", ImVec2(0.0f, 28.0f)))
      pending_ = [this, start = atm::gen::camera_at(shot, 0.0)] {
        // The end, to start with: a third of the way nearer to what it looks at; then moved like the start.
        const json p = start["position"], t = start["target"];
        json end = json::array();
        for (int i = 0; i < 3; ++i)
          end.push_back(r3(float(p[i].get<double>() + (t[i].get<double>() - p[i].get<double>()) / 3.0)));
        json done;
        if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {"camera_end", {{"position", end}}}}, done)) {
          refresh();
          shot_cam_end_ = true;
          shot_move_t_ = 1.0f;
          say("The camera now moves in the shot: this is where it ends. Move it like the start; Start goes back to the start.", false, true);
        }
      };
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Give the camera a place to end: it moves there during the shot");
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    if (!acts)
      return;
  }
  const bool cam = atm::gen::camera_moves(shot);
  if (cam && soft_button("shot_cam_start", "Start", ImVec2(70.0f, 28.0f), true, !shot_cam_end_)) {
    shot_cam_end_ = false;
    shot_move_t_ = 0.0f;
    shot_move_play_from_ = -1.0;
    shot_lens_active_ = shot_cam_active_ = false;
  }
  if (cam)
    ImGui::SameLine(0.0f, 4.0f);
  if (cam && soft_button("shot_cam_end", "End", ImVec2(70.0f, 28.0f), true, shot_cam_end_)) {
    shot_cam_end_ = true;
    shot_move_t_ = 1.0f;
    shot_move_play_from_ = -1.0;
    shot_lens_active_ = shot_cam_active_ = false;
  }
  if (cam)
    ImGui::SameLine(0.0f, 4.0f);
  if (cam && soft_button("shot_move_remove", "No move", ImVec2(0.0f, 28.0f)))
    pending_ = [this] {
      json done;
      if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {"camera_end", nullptr}}, done)) {
        refresh();
        shot_cam_end_ = false;
        shot_move_t_ = 0.0f;
        say("The camera is still again. Ctrl+Z brings the move back.", false, true);
      }
    };
  ImGui::PushTextWrapPos(0.0f);
  if (cam) {
    ImGui::TextColored(hexv(look::fg2), "%s", atm::gen::camera_move_words(shot, 5.0).c_str());
    ui_mark("shot_move_words");
  }
  if (atm::gen::camera_follows(shot)) {
    const double seconds = atm::gen::shot_seconds(scene, shot);
    const std::string words = atm::gen::camera_follow_words(scene, shot, object_in(doc_, "cast"), seconds);
    if (!words.empty()) {
      ImGui::TextColored(hexv(look::fg2), "%s", words.c_str());
      ui_mark("shot_follow_words");
    }
    bool first = true;
    for (const std::string &warn : atm::gen::follow_warnings(scene, shot, object_in(doc_, "cast"), seconds)) {
      ImGui::TextColored(hexv(look::accent2), "%s", warn.c_str());
      if (first)
        ui_mark("shot_follow_warning");
      first = false;
    }
  }
  if (acts) { // the people's part of the scene's action in this shot (World: Add where they go)
    ImGui::TextColored(hexv(look::fg2), "%s", atm::gen::action_words(scene, shot, object_in(doc_, "cast"), 5.0).c_str());
    ui_mark("shot_action_words");
    for (const std::string &warn : atm::gen::action_warnings(scene, shot, object_in(doc_, "cast"), 5.0))
      ImGui::TextColored(hexv(look::accent2), "%s", warn.c_str());
  }
  ImGui::PopTextWrapPos();
  if (soft_button("shot_move_play", shot_move_play_from_ >= 0.0 ? "Stop" : "Play", ImVec2(60.0f, 24.0f))) {
    shot_move_play_from_ = shot_move_play_from_ >= 0.0 ? -1.0 : ImGui::GetTime();
    shot_camera_view_ = true;
  }
  ImGui::SameLine(0.0f, 6.0f);
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::SliderFloat("##shot_move_t", &shot_move_t_, 0.0f, 1.0f, "")) {
    shot_move_play_from_ = -1.0;
    shot_camera_view_ = true;
  }
  ui_mark("field:shot_move_t");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The camera along its move, in the camera view");
  if (cam)
    ImGui::TextColored(hexv(look::fg3), "Editing the %s of the move", shot_cam_end_ ? "end" : "start");
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
}

// A camera that follows people who walk (Step 12): "Follow" (nobody, or the people placed: a tick each), then whether it moves with
// them or stays and turns. A follow takes a camera end away (the engine does), so the two never meet.
void App::draw_shot_follow(const json &scene, const json &shot) {
  const json &cast = object_in(doc_, "cast"), &placements = object_in(scene, "placements");
  std::vector<std::pair<std::string, std::string>> people; // placement, name
  for (auto p = placements.begin(); p != placements.end(); ++p) {
    const json &entry = object_in(cast, p->value("entry", std::string()).c_str());
    if (entry.value("kind", std::string("character")) == "character" && !entry.empty())
      people.emplace_back(p.key(), entry.value("name", p.key()));
  }
  if (people.empty())
    return;
  const json follow = shot.value("follow", json());
  std::vector<std::string> who;
  if (follow.is_object() && follow.value("who", json()).is_array())
    for (const json &w : follow["who"])
      if (w.is_string())
        who.push_back(w.get<std::string>());
  std::string label;
  for (const auto &[pid, name] : people)
    if (std::find(who.begin(), who.end(), pid) != who.end())
      label += (label.empty() ? "" : ", ") + name;
  const auto update = [this](json value, std::string said) {
    pending_ = [this, value = std::move(value), said = std::move(said)] {
      json done;
      if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {"follow", value}}, done)) {
        refresh();
        shot_cam_end_ = false;
        say(said, false, true);
      }
    };
  };
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(hexv(look::fg3), "Follow");
  ImGui::SameLine(0.0f, 8.0f);
  ImGui::SetNextItemWidth(std::min(220.0f, ImGui::GetContentRegionAvail().x));
  if (ImGui::BeginCombo("##shot_follow", label.empty() ? "Nobody" : label.c_str())) {
    if (ImGui::Selectable("Nobody", who.empty()) && !who.empty())
      update(nullptr, "The camera no longer follows anyone. Ctrl+Z brings it back.");
    for (const auto &[pid, name] : people) {
      bool on = std::find(who.begin(), who.end(), pid) != who.end();
      if (ImGui::Checkbox(name.c_str(), &on)) {
        json now = json::array();
        for (const auto &[other, unused] : people)
          if (other == pid ? on : std::find(who.begin(), who.end(), other) != who.end())
            now.push_back(other);
        if (now.empty())
          update(nullptr, "The camera no longer follows anyone. Ctrl+Z brings it back.");
        else
          update({{"who", now}}, atm::gen::camera_moves(shot) ? "The camera follows " + name + " now, in place of its move. Ctrl+Z brings the move back."
                                                               : "The camera follows " + name + " now: it goes with the walk.");
      }
      ui_mark("shot_follow_pick:" + name);
    }
    ImGui::EndCombo();
  }
  ui_mark("shot_follow");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("The camera goes with people who walk in the shot (give them where they go in World)");
  if (!who.empty()) {
    const bool turns = follow.value("how", std::string("move")) == "turn";
    if (soft_button("shot_follow_move", "Moves with them", ImVec2(0.0f, 28.0f), true, !turns) && turns)
      update({{"how", "move"}}, "The camera moves with them, keeping its distance.");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The camera goes along with them: beside, ahead or behind, as it stands at the start");
    ImGui::SameLine(0.0f, 4.0f);
    if (soft_button("shot_follow_turn", "Stays and turns", ImVec2(0.0f, 28.0f), true, turns) && !turns)
      update({{"how", "turn"}}, "The camera stays where it stands and pans with them.");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The camera stays where it stands and turns to keep them in the frame");
  }
  ImGui::Dummy(ImVec2(0.0f, 2.0f));
}

// The lines this shot carries (Step 11): a box for each line of the scene; then who speaks to whom in it as the 3D has them, what will
// not work, and the length the lines need (shot.generate makes the shot that long).
void App::draw_shot_lines(const json &scene, const json &shot) {
  const json lines = scene.value("lines", json()).is_array() ? scene["lines"] : json::array();
  if (lines.empty())
    return;
  const json &cast = object_in(doc_, "cast"), &placements = object_in(scene, "placements");
  const auto name_of = [&](const std::string &pid) {
    return object_in(cast, object_in(placements, pid.c_str()).value("entry", std::string()).c_str()).value("name", std::string("?"));
  };
  const json carried = shot.value("lines", json()).is_array() ? shot["lines"] : json::array();
  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  ImGui::TextColored(hexv(look::fg3), "Lines said in this shot");
  ImGui::PushTextWrapPos(0.0f);
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string id = lines[i].value("id", std::string());
    bool on = std::find(carried.begin(), carried.end(), json(id)) != carried.end();
    ImGui::PushID(id.c_str());
    if (ImGui::Checkbox("##said", &on)) {
      json now = json::array();
      for (const json &l : lines)
        if (l.value("id", std::string()) == id ? on : std::find(carried.begin(), carried.end(), l["id"]) != carried.end())
          now.push_back(l["id"]);
      pending_ = [this, now] {
        json done;
        if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {"lines", now.empty() ? json(nullptr) : now}}, done))
          refresh();
      };
    }
    ui_mark("shot_line:" + std::to_string(i));
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::TextColored(hexv(on ? look::fg : look::fg3), "%s: %s", name_of(lines[i].value("who", std::string())).c_str(), lines[i].value("text", std::string()).c_str());
    ImGui::PopID();
  }
  if (!carried.empty()) {
    const double aspect = double(std::max(1, canvas_w_)) / double(std::max(1, canvas_h_));
    const json talk = atm::gen::shot_dialogue(scene, shot, cast, aspect);
    std::string words = talk.value("talk", std::string());
    int n = 0;
    for (const json &s : talk.value("subjects", json::array())) // <Subject N> back to the names, for people
      for (const std::string tag = "<Subject " + std::to_string(++n) + ">"; words.find(tag) != std::string::npos;)
        words.replace(words.find(tag), tag.size(), s.value("name", std::string()));
    ImGui::TextColored(hexv(look::fg2), "%s", words.c_str());
    ui_mark("shot_talk_words");
    bool first = true;
    for (const std::string &warn : atm::gen::line_warnings(scene, shot, cast, 0.0)) {
      ImGui::TextColored(hexv(look::accent2), "%s", warn.c_str());
      if (std::exchange(first, false))
        ui_mark("shot_line_warning");
    }
    const double need = atm::gen::lines_seconds(atm::gen::shot_lines(scene, shot)), made = atm::gen::shot_seconds(scene, shot);
    ImGui::TextColored(hexv(look::fg3), made > need ? "Made %.1f s long, as the walk needs" : "Made %.1f s long, as the lines need", made);
    ui_mark("shot_line_seconds");
  }
  ImGui::PopTextWrapPos();
}

// ---- the Shot panel: name, lens and camera ---------------------------------------------------------------------------------------------

void App::draw_shot_properties() {
  ATM_PROFILE_SCOPE("ui.shot_properties");
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::panel));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
  ImGui::Begin("Shot", nullptr, ImGuiWindowFlags_NoTitleBar);
  solo_panel();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  const json &scene = object_in(object_in(doc_, "scenes"), shot_scene_.c_str());
  const json &shot = object_in(object_in(scene, "shots"), selected_shot_.c_str());
  if (!selected_placement_.empty())
    draw_placement_form();
  ImGui::PushFont(g_fonts.bold, 15.0f);
  ImGui::TextUnformatted("Shot");
  ImGui::PopFont();
  if (shot.empty()) {
    panel_hint("The name, lens and camera of the shot selected in Shots.");
    ImGui::End();
    return;
  }
  ImGui::TextColored(hexv(look::fg3), "in %s", scene.value("name", shot_scene_).c_str());
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  const json camera = shot_camera_edited(shot);

  if (!shot_name_active_)
    std::snprintf(shot_name_buf_, sizeof shot_name_buf_, "%s", shot.value("name", std::string()).c_str());
  ImGui::TextColored(hexv(look::fg3), "Name");
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputText("##shot_name", shot_name_buf_, sizeof shot_name_buf_);
  ui_mark("field:shot_name");
  shot_name_active_ = ImGui::IsItemActive();
  if (ImGui::IsItemDeactivatedAfterEdit() && shot_name_buf_[0])
    pending_ = [this, name = std::string(shot_name_buf_)] {
      json done;
      if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {"name", name}}, done))
        refresh();
    };

  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  draw_shot_video(scene, shot);
  ImGui::Dummy(ImVec2(0.0f, 10.0f));
  ImGui::PushFont(g_fonts.bold, 13.0f);
  ImGui::TextUnformatted("Camera");
  ImGui::PopFont();
  draw_shot_move(scene, shot);
  ImGui::TextColored(hexv(look::fg3), "Lens (focal length on a full-frame camera)");
  if (!shot_lens_active_)
    shot_lens_edit_ = camera.value("lens_mm", 35.0f);
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::DragFloat("##shot_lens", &shot_lens_edit_, 0.25f, 4.0f, 1200.0f, "%.0f mm", ImGuiSliderFlags_AlwaysClamp);
  ui_mark("field:shot_lens");
  shot_lens_active_ = ImGui::IsItemActive();
  if (ImGui::IsItemDeactivatedAfterEdit())
    pending_ = [this, lens = std::round(double(shot_lens_edit_) * 10.0) / 10.0] { shot_set_camera({{"lens_mm", lens}}); };
  for (const int mm : {18, 24, 35, 50, 85, 135}) {
    char id[24], label[16];
    std::snprintf(id, sizeof id, "lens_%d", mm);
    std::snprintf(label, sizeof label, "%d", mm);
    if (mm != 18)
      ImGui::SameLine(0.0f, 4.0f);
    const bool on = std::fabs(camera.value("lens_mm", 35.0) - mm) < 0.05;
    if (soft_button(id, label, ImVec2(0.0f, 26.0f), true, on))
      pending_ = [this, mm] { shot_set_camera({{"lens_mm", mm}}); };
  }
  ImGui::TextColored(hexv(look::fg3), "18 wide, 35 normal, 85 portrait, 135 tele");

  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  if (!shot_cam_active_) {
    float p[3] = {0.0f, 1.6f, 6.0f}, t[3] = {0.0f, 1.2f, 0.0f};
    point_of(camera, "position", p);
    point_of(camera, "target", t);
    for (int i = 0; i < 3; ++i) {
      shot_cam_edit_[i] = p[i];
      shot_cam_edit_[3 + i] = t[i];
    }
  }
  bool active = false;
  ImGui::TextColored(hexv(look::fg3), "Camera at (m)");
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::DragFloat3("##shot_position", shot_cam_edit_, 0.01f, -1000.0f, 1000.0f, "%.2f");
  ui_mark("field:shot_position");
  active = active || ImGui::IsItemActive();
  const bool moved = ImGui::IsItemDeactivatedAfterEdit();
  ImGui::TextColored(hexv(look::fg3), "Looking at (m)");
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::DragFloat3("##shot_target", shot_cam_edit_ + 3, 0.01f, -1000.0f, 1000.0f, "%.2f");
  ui_mark("field:shot_target");
  active = active || ImGui::IsItemActive();
  if (moved || ImGui::IsItemDeactivatedAfterEdit()) {
    const float *e = shot_cam_edit_;
    pending_ = [this, a = std::vector<float>(e, e + 6)] {
      shot_set_camera({{"position", {r3(a[0]), r3(a[1]), r3(a[2])}}, {"target", {r3(a[3]), r3(a[4]), r3(a[5])}}});
    };
  }
  shot_cam_active_ = active;
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  if (soft_button("shot_camera_from_free_view", "Camera from the free view", ImVec2(0.0f, 28.0f), has_orbit_[1] || view_owner_ == 1))
    pending_ = [this] { shot_camera_from_view(); };
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Put the camera where the free view (the Free button over the picture) looks from");
  // The part of the scene's action this shot shows (Step 10), when someone in the scene moves.
  bool scene_acts = false;
  for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p)
    scene_acts = scene_acts || atm::gen::placement_moves(*p);
  if (scene_acts) {
    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    ImGui::TextColored(hexv(look::fg3), "Shows the scene's action from / to");
    if (!shot_span_active_) {
      const auto sp = atm::gen::shot_span(shot);
      shot_span_edit_[0] = float(sp[0]);
      shot_span_edit_[1] = float(sp[1]);
    }
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::DragFloat2("##shot_span", shot_span_edit_, 0.01f, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ui_mark("field:shot_span");
    shot_span_active_ = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) {
      const double from = std::round(std::min(shot_span_edit_[0], 0.99f) * 100.0) / 100.0;
      const double to = std::max(std::round(shot_span_edit_[1] * 100.0) / 100.0, from + 0.01);
      pending_ = [this, from, to] {
        json done;
        const json span = from <= 0.0 && to >= 1.0 ? json(nullptr) : json::array({from, to});
        if (rpc("shot.update", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}, {"span", span}}, done))
          refresh();
      };
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("0 is the start of the scene's action, 1 its end: each shot can show its own part of the walk");
  }
  draw_shot_lines(scene, shot);
  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  ImGui::TextColored(hexv(look::fg2), "Frame %d x %d (the Sequence)", canvas_w_, canvas_h_);
  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  draw_shot_guides(scene, shot);
  ImGui::Dummy(ImVec2(0.0f, 10.0f));
  if (soft_button("shot_delete", "Delete the shot", ImVec2(0.0f, 28.0f)))
    pending_ = [this] {
      json done;
      if (rpc("shot.delete", {{"project", project_path_}, {"shot", selected_shot_}, {"scene", shot_scene_}}, done)) {
        selected_shot_.clear();
        refresh();
      }
    };
  panel_hint("The camera is where the shot is seen from: every shot of a scene sees the same blocking. In the Camera view, drag to "
             "turn it and right-drag to move it; or frame the Free view and use Camera from view.");
  ImGui::End();
}

} // namespace atm::editor
