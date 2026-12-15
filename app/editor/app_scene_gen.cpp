// "Generate the scene" (docs/plans/world-and-3d-workspace.md, Step 8c): every shot of a scene made in its order by scene.generate, one
// job. The button asks the engine first what may look wrong at the cuts (check_only) and shows it with the shots; Generate starts the job;
// the button's place shows its progress and a Stop until it ends; the clips are in the Edit timeline one after another.

#include "app.hpp"

#include <algorithm>
#include <imgui.h>

#include "app_support.hpp"
#include "uidriver.hpp"

namespace atm::editor {

// The button, or the progress of the scene being made, for the scene `scene_id`. `mark` names the button (button:<mark>).
void App::draw_scene_generate(const std::string &scene_id, const std::string &mark) {
  if (!scene_job_.empty() && scene_job_scene_ == scene_id) {
    const double total = scene_job_state_.value("units_total", 0.0), done = scene_job_state_.value("units_done", 0.0);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, hexv(look::accent));
    ImGui::ProgressBar(total > 0.0 ? float(done / total) : 0.0f, ImVec2(-1.0f, 6.0f), "");
    ImGui::PopStyleColor();
    ui_mark("scene_generate:working");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::fg2), "%s", scene_job_state_.value("detail", std::string("Making the scene")).c_str());
    ImGui::PopTextWrapPos();
    if (soft_button((mark + "_stop").c_str(), "Stop", ImVec2(80.0f, 28.0f))) {
      json unused;
      rpc("jobs.cancel", {{"job_id", scene_job_}}, unused);
      next_scene_job_poll_ = 0.0;
    }
    return;
  }
  const bool busy = !scene_job_.empty();
  if (soft_button(mark.c_str(), "Generate the scene", ImVec2(ImGui::GetContentRegionAvail().x, 30.0f), !busy))
    pending_ = [this, scene_id] { scene_generate_check(scene_id); };
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(busy ? "Another scene is being made" : "Make every shot of the scene in its order, one after another in the timeline");
}

void App::scene_generate_check(const std::string &scene_id, bool split, bool split_lines) {
  json checked;
  if (!rpc("scene.generate", {{"project", project_path_}, {"scene", scene_id}, {"check_only", true}, {"split_action", split}, {"split_lines", split_lines}}, checked))
    return;
  const bool fresh = scene_gen_ask_ != scene_id; // a new question: what is offered starts on when the cuts need it
  // Two shots that repeat the walk: the split is offered, on to start with (the cuts are checked again with it).
  if (!split && fresh)
    for (const json &c : checked.value("cuts", json::array()))
      if (c.value("kind", std::string()) == "repeat") {
        scene_gen_split_ = true;
        return scene_generate_check(scene_id, true, split_lines);
      }
  // Lines that no shot says, or one line said in two shots in a row: sharing the lines out is offered, on to start with (Step 11).
  if (!split_lines && fresh) {
    const json &scene = object_in(object_in(doc_, "scenes"), scene_id.c_str());
    bool unsaid = scene.value("lines", json()).is_array() && !scene["lines"].empty();
    for (auto h = object_in(scene, "shots").begin(); h != object_in(scene, "shots").end(); ++h)
      unsaid = unsaid && !(h->value("lines", json()).is_array() && !(*h)["lines"].empty());
    bool twice = false;
    for (const json &c : checked.value("cuts", json::array()))
      twice = twice || c.value("kind", std::string()) == "line_twice";
    if (unsaid || twice) {
      scene_gen_split_lines_ = true;
      return scene_generate_check(scene_id, split, true);
    }
  }
  if (fresh && !split)
    scene_gen_split_ = false;
  if (fresh && !split_lines)
    scene_gen_split_lines_ = false;
  scene_gen_check_ = std::move(checked);
  scene_gen_ask_ = scene_id;
}

void App::scene_generate_start() {
  const std::string scene_id = std::exchange(scene_gen_ask_, std::string());
  json params = {{"project", project_path_}, {"scene", scene_id}};
  if (scene_gen_split_)
    params["split_action"] = true;
  if (scene_gen_split_lines_)
    params["split_lines"] = true;
  if (!shot_model_.empty())
    params["model"] = shot_model_;
  json started;
  if (!rpc("scene.generate", params, started))
    return;
  scene_job_ = started.value("job_id", std::string());
  scene_job_scene_ = scene_id;
  scene_job_state_ = {{"state", "running"}, {"detail", "Starting"}};
  next_scene_job_poll_ = 0.0;
  const size_t n = started.value("shots", json::array()).size();
  say("Making the " + std::to_string(n) + (n == 1 ? " shot" : " shots") + " of \"" +
          object_in(object_in(doc_, "scenes"), scene_id.c_str()).value("name", scene_id) + "\" in their order.",
      false, false);
}

void App::poll_scene_job(double now) {
  if (scene_job_.empty() || now < next_scene_job_poll_)
    return;
  next_scene_job_poll_ = now + 0.25;
  json job;
  RpcError error;
  if (!client_.call("jobs.get", {{"job_id", scene_job_}}, job, error)) {
    scene_job_.clear();
    return;
  }
  scene_job_state_ = std::move(job);
  const std::string state = scene_job_state_.value("state", std::string());
  if (state == "running")
    return;
  scene_job_.clear();
  refresh(); // the shots have their frames and clips now
  const std::string name = object_in(object_in(doc_, "scenes"), scene_job_scene_.c_str()).value("name", scene_job_scene_);
  if (state == "done") {
    const size_t n = scene_job_state_.value("result", json::object()).value("clips", json::array()).size();
    say("Made the " + std::to_string(n) + (n == 1 ? " shot" : " shots") + " of \"" + name + "\": they are in the timeline one after another.", false, false);
  } else if (state == "cancelled") {
    say("Stopped making \"" + name + "\". What was made is kept; Ctrl+Z takes it back.", false, true);
  } else {
    say(scene_job_state_.value("error", json::object()).value("message", std::string("The scene could not be made.")), true, true);
  }
}

// The question before a scene is made: its shots in order and what may look wrong at the cuts.
void App::draw_scene_generate_ask() {
  if (scene_gen_ask_.empty())
    return;
  ImGuiViewport *vp = ImGui::GetMainViewport();
  ImGui::OpenPopup("Generate the scene");
  ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(520.0f * s_, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_PopupBg, hexv(look::panel));
  ImGui::PushStyleColor(ImGuiCol_Border, hexv(look::line2));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f, 18.0f));
  const bool open = ImGui::BeginPopupModal("Generate the scene", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(2);
  if (!open)
    return;
  const std::string name = object_in(object_in(doc_, "scenes"), scene_gen_ask_.c_str()).value("name", scene_gen_ask_);
  const json shots = scene_gen_check_.value("shots", json::array()), cuts = scene_gen_check_.value("cuts", json::array());
  ImGui::PushFont(g_fonts.bold, 18.0f);
  ImGui::Text("Generate \"%s\"", name.c_str());
  ImGui::PopFont();
  ImGui::Spacing();
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextColored(hexv(look::fg2), "%zu %s, made in this order and put one after another in the timeline. First frames that are missing or "
                                      "out of date are made first. One Ctrl+Z takes it all back.",
                     shots.size(), shots.size() == 1 ? "shot" : "shots");
  ImGui::Spacing();
  for (size_t i = 0; i < shots.size(); ++i)
    ImGui::TextColored(hexv(look::fg), "%zu. %s", i + 1, shots[i].get<std::string>().c_str());
  ImGui::Spacing();
  if (cuts.empty()) {
    ImGui::TextColored(hexv(look::fg3), "Nothing found at the cuts.");
    ui_mark("scene_generate:cuts_fine");
  } else {
    ImGui::TextColored(hexv(look::fg2), "To look at before (the shots are still made):");
    for (const json &c : cuts) {
      ImGui::TextColored(hexv(look::accent2), "- %s", c.value("text", std::string()).c_str());
      ui_mark("scene_generate:cut_" + c.value("kind", std::string()));
    }
  }
  for (const json &w : scene_gen_check_.value("warnings", json::array()))
    ImGui::TextColored(hexv(look::accent2), "- %s", w.get<std::string>().c_str());
  ImGui::PopTextWrapPos();
  // Someone moves in the scene and the shots repeat it, or it is split already: each shot its part of the action, in order.
  bool offer = scene_gen_split_;
  for (const json &c : cuts)
    offer = offer || c.value("kind", std::string()) == "repeat";
  if (offer) {
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    bool split = scene_gen_split_;
    if (ImGui::Checkbox("Split the action over the shots (each shows its part, in order)", &split)) {
      scene_gen_split_ = split;
      pending_ = [this, id = scene_gen_ask_, split, lines = scene_gen_split_lines_] { scene_generate_check(id, split, lines); };
    }
    ui_mark("scene_generate:split");
  }
  // The scene has lines: share them over the shots in order, a new speaker in a new shot (Step 11).
  if (const json &sc = object_in(object_in(doc_, "scenes"), scene_gen_ask_.c_str()); sc.value("lines", json()).is_array() && !sc["lines"].empty()) {
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    bool share = scene_gen_split_lines_;
    if (ImGui::Checkbox("Share the lines over the shots (a new speaker in a new shot)", &share)) {
      scene_gen_split_lines_ = share;
      pending_ = [this, id = scene_gen_ask_, split = scene_gen_split_, share] { scene_generate_check(id, split, share); };
    }
    ui_mark("scene_generate:split_lines");
  }
  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  bool close = false;
  if (soft_button("scene_generate_go", "Generate", ImVec2(110.0f, 30.0f), !shots.empty(), true)) {
    pending_ = [this] { scene_generate_start(); };
    close = true;
  }
  ImGui::SameLine();
  if (soft_button("scene_generate_cancel", "Cancel", ImVec2(96.0f, 30.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    scene_gen_ask_.clear();
    close = true;
  }
  if (close)
    ImGui::CloseCurrentPopup();
  ImGui::EndPopup();
}

} // namespace atm::editor
