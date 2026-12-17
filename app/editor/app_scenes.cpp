// Scenes in the World workspace (atm_gen world.hpp): the Scenes group of the Outliner, placing the cast in a scene, and the
// forms in Properties for a placement and for a scene. Every change is one of the engine's scene.* Tools, so Undo takes it
// back; the viewport (app_world.cpp, viewport.hpp) shows the scene that is open.
#include "app_support.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <imgui.h>
#include "atm/base/profiler.hpp"
#include "atm/gen/cast.hpp"
#include "atm/gen/stand_in.hpp"
#include "atm/gen/world.hpp"
#include "uidriver.hpp"
#include "viewport.hpp"

namespace atm::editor {

namespace {

double round_to(double v, double step) { return std::round(v / step) * step; }

// A name as a UI test mark: the test script splits its words at spaces.
std::string mark_of(std::string name) {
  std::replace(name.begin(), name.end(), ' ', '_');
  return name;
}

// The scenes in their order (scene_order), each with its ID.
std::vector<std::pair<std::string, const json *>> ordered_scenes(const json &doc) {
  std::vector<std::pair<std::string, const json *>> out;
  const json &scenes = object_in(doc, "scenes");
  const auto order = doc.is_object() ? doc.find("scene_order") : doc.end();
  if (doc.is_object() && order != doc.end() && order->is_array())
    for (const json &id : *order)
      if (id.is_string() && scenes.contains(id.get<std::string>()) && scenes[id.get<std::string>()].is_object())
        out.emplace_back(id.get<std::string>(), &scenes[id.get<std::string>()]);
  return out;
}

// What a placement is called in lists: its entry's name, and a number when the entry stands in the scene more than once.
std::vector<std::pair<std::string, std::string>> placement_names(const json &scene, const json &cast) {
  std::vector<std::pair<std::string, std::string>> out;
  std::map<std::string, int> seen;
  for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p) {
    if (!p->is_object())
      continue;
    const std::string entry = p->value("entry", std::string());
    const std::string name = object_in(cast, entry.c_str()).value("name", entry);
    const int n = ++seen[name];
    out.emplace_back(p.key(), n == 1 ? name : name + " " + std::to_string(n));
  }
  std::stable_sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
  return out;
}

} // namespace

void App::world_open_scene(const std::string &id) {
  if (world_scene_ == id)
    return;
  world_scene_ = id;
  selected_placement_.clear();
  world_needs_frame_ = true;
}

bool App::entry_model(const json &entry, const std::string &pose, SceneItem &item) const {
  const fs::path dir(std::u8string(project_path_.begin(), project_path_.end()));
  std::string path;
  if (atm::gen::uses_stand_in(entry)) {
    path = atm::gen::stand_in_file(dir, entry, pose);
    item.scale = 1.0f;
    item.up_z = false;
  } else {
    const std::string rel = atm::gen::cast_model(entry);
    if (rel.empty())
      return false;
    const fs::path raw(std::u8string(rel.begin(), rel.end()));
    const std::u8string u8 = (raw.is_absolute() ? raw : dir / raw).u8string();
    path.assign(u8.begin(), u8.end());
    const json &model = entry["model"];
    item.scale = model.value("scale", 1.0f);
    item.up_z = model.value("up", std::string("y")) == "z";
  }
  item.path = path;
  item.name = entry.value("name", std::string());
  return !path.empty();
}

std::vector<SceneItem> App::scene_items(const json &scene, int &without, double t, bool ghosts, std::vector<std::array<float, 6>> *paths) const {
  const json &cast = object_in(doc_, "cast");
  std::vector<SceneItem> items;
  // The set, around everything and not picked; then each placement where it is at `t`, a person in their pose there.
  const std::string set = scene.value("set", json()).is_string() ? scene["set"].get<std::string>() : std::string();
  if (SceneItem item; !set.empty() && entry_model(object_in(cast, set.c_str()), "standing", item)) {
    item.id = "set:" + set;
    item.placed = true;
    item.pickable = false;
    items.push_back(std::move(item));
  }
  const auto put = [](SceneItem &item, const json &at) {
    const json pos = at.value("position", json::array({0.0, 0.0, 0.0}));
    for (int i = 0; i < 3; ++i)
      item.position[i] = pos.is_array() && pos.size() == 3 && pos[size_t(i)].is_number() ? pos[size_t(i)].get<float>() : 0.0f;
    item.turn = at.value("turn", 0.0f);
  };
  for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p) {
    const json &entry = object_in(cast, p->value("entry", std::string()).c_str());
    const bool moves = atm::gen::placement_moves(*p);
    // The selected one with End chosen stands at its end; the others where the action has them at t.
    const double here = moves && p.key() == selected_placement_ && place_end_ ? 1.0 : t;
    const json now = atm::gen::where_at(scene, cast, p.key(), here); // a thing: in a hand, or where it was put (Step 13)
    SceneItem item;
    if (!entry_model(entry, now.value("pose", std::string("standing")), item)) {
      ++without;
      continue;
    }
    item.id = p.key();
    item.placed = true;
    put(item, now);
    items.push_back(std::move(item));
    if (!ghosts || !moves)
      continue;
    const json other = atm::gen::placement_at(scene, *p, here >= 1.0 ? 0.0 : 1.0); // the other end of the walk, faint
    SceneItem ghost;
    if (entry_model(entry, other.value("pose", std::string("standing")), ghost)) {
      ghost.id = p.key() + "/~";
      ghost.placed = true;
      ghost.ghost = true;
      put(ghost, other);
      items.push_back(std::move(ghost));
    }
    if (paths) {
      // The walk's line on the ground, through the points on the way (Step 13).
      std::vector<json> points = {atm::gen::placement_at(scene, *p, 0.0)["position"]};
      for (const json &v : (*p)["end"].value("via", json::array()))
        if (v.is_array() && v.size() == 3)
          points.push_back(v);
      points.push_back(atm::gen::placement_at(scene, *p, 1.0)["position"]);
      for (size_t i = 0; i + 1 < points.size(); ++i) {
        const json &a = points[i], &b = points[i + 1];
        paths->push_back({a[0].get<float>(), a[1].get<float>(), a[2].get<float>(), b[0].get<float>(), b[1].get<float>(), b[2].get<float>()});
        if (i > 0) { // a point on the way: a small cross on the ground
          const float x = a[0].get<float>(), y = a[1].get<float>(), z = a[2].get<float>();
          paths->push_back({x - 0.15f, y, z - 0.15f, x + 0.15f, y, z + 0.15f});
          paths->push_back({x - 0.15f, y, z + 0.15f, x + 0.15f, y, z - 0.15f});
        }
      }
    }
  }
  return items;
}

void App::place_pick(const json &scene, const std::string &picked) {
  const size_t mark = picked.rfind("/~");
  const std::string pid = mark == std::string::npos ? picked : picked.substr(0, mark);
  const json &placements = object_in(scene, "placements");
  if (!placements.contains(pid))
    return;
  const bool other_end = mark != std::string::npos;
  place_end_ = other_end ? (selected_placement_ == pid ? !place_end_ : true) : (selected_placement_ == pid && place_end_);
  place_form_active_ = false;
  world_select(placements[pid].value("entry", std::string()));
  selected_placement_ = pid;
}

void App::place_moved(const json &scene, const std::string &pid, const float position[3], float turn) {
  const json &placement = object_in(object_in(scene, "placements"), pid.c_str());
  while (turn > 180.0f)
    turn -= 360.0f;
  while (turn <= -180.0f)
    turn += 360.0f;
  const json where = {{"position", {round_to(position[0], 0.001), round_to(position[1], 0.001), round_to(position[2], 0.001)}}, {"turn", round_to(turn, 0.1)}};
  json m = {{"placement", pid}};
  if (place_end_ && atm::gen::placement_moves(placement))
    m["end"] = where;
  else
    m.update(where);
  world_scene_update({{"move", json::array({m})}}, "move");
}

void App::use_view(int owner) {
  if (!scene_view_)
    scene_view_ = std::make_unique<SceneView>();
  if (view_owner_ == owner)
    return;
  orbits_[view_owner_] = scene_view_->orbit();
  has_orbit_[view_owner_] = true;
  view_owner_ = owner;
  if (has_orbit_[owner]) {
    scene_view_->set_orbit(orbits_[owner]);
  } else {
    scene_view_->set_orbit(Orbit{}); // its own lens, not the one a shot's camera was seen through
    scene_view_->reframe(owner != 0 || !world_scene_.empty());
  }
}

void App::world_new_scene() {
  const json &scenes = object_in(doc_, "scenes");
  std::string name;
  for (size_t n = scenes.size() + 1; name.empty(); ++n) {
    name = "Scene " + std::to_string(n);
    for (const auto &[id, scene] : ordered_scenes(doc_))
      if (scene->value("name", std::string()) == name)
        name.clear();
  }
  json made;
  if (!rpc("scene.create", {{"project", project_path_}, {"name", name}}, made))
    return;
  refresh();
  world_open_scene(made.value("id", std::string()));
  selected_entity_.clear(); // Properties shows the new scene
  cast_editing_ = false;
  clear_pick();
  outliner_closed_[3] = false;
  say("Made \"" + name + "\". Drag characters, places and props from the Outliner into the viewport to place them.", false, true);
}

void App::world_scene_update(json params, const char *what) {
  if (world_scene_.empty())
    return;
  params["project"] = project_path_;
  params["scene"] = world_scene_;
  json done;
  if (rpc("scene.update", params, done))
    refresh();
  else
    (void)what; // rpc has said why
}

void App::world_place(const std::string &entry, const float *at) {
  if (world_scene_.empty() || entry.empty())
    return;
  float here[3] = {0.0f, 0.0f, 0.0f};
  if (!at && scene_view_ && viewport_size_.x > 0.0f)
    scene_view_->ground_at(ImVec2(viewport_at_.x + viewport_size_.x * 0.5f, viewport_at_.y + viewport_size_.y * 0.5f), here);
  const float *p = at ? at : here;
  json done;
  if (!rpc("scene.update",
           {{"project", project_path_},
            {"scene", world_scene_},
            {"place", json::array({{{"entry", entry}, {"position", {round_to(p[0], 0.01), 0.0, round_to(p[2], 0.01)}}, {"turn", 0.0}}})}},
           done))
    return;
  refresh();
  world_select(entry);
  selected_placement_ = done.value("id_map", json::object()).value("$new:p0", std::string());
}

void App::world_unplace() {
  if (world_scene_.empty() || selected_placement_.empty())
    return;
  const std::string gone = selected_placement_;
  selected_placement_.clear();
  world_scene_update({{"unplace", json::array({gone})}}, "unplace");
}

void App::world_delete() {
  if (!world_scene_.empty() && !selected_placement_.empty()) {
    const std::string name = object_in(object_in(doc_, "cast"), selected_entity_.c_str()).value("name", selected_entity_);
    world_unplace();
    say("Took \"" + name + "\" out of the scene. It is still in the cast.", false, true);
    return;
  }
  world_delete_entity();
}

// The Scenes group: the cast's lineup, then each scene in order; the open one lists what stands in it.
void App::draw_outliner_scenes(ImDrawList *dl, float row_w) {
  const json &cast = object_in(doc_, "cast");
  const auto scenes = ordered_scenes(doc_);
  ImGui::PushID("scenes");
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const float h = 28.0f;
  ImGui::InvisibleButton("##group", ImVec2(std::max(1.0f, row_w - 30.0f), h));
  ui_mark("outliner_group:Scenes");
  if (ImGui::IsItemClicked())
    outliner_closed_[3] = !outliner_closed_[3];
  const bool group_hot = ImGui::IsItemHovered();
  ImGui::SameLine(0.0f, 0.0f);
  ImGui::InvisibleButton("##add", ImVec2(30.0f, h));
  ui_mark("button:outliner_new_scene");
  const bool add_hot = ImGui::IsItemHovered();
  if (add_hot)
    ImGui::SetTooltip("Add a scene");
  if (ImGui::IsItemClicked())
    pending_ = [this] { world_new_scene(); };
  if (group_hot)
    dl->AddRectFilled(at, ImVec2(at.x + row_w - 30.0f, at.y + h), hex(look::raised, 120), 6.0f);
  const float cx = at.x + 10.0f, cy = at.y + h * 0.5f;
  if (outliner_closed_[3])
    dl->AddTriangleFilled(ImVec2(cx - 3.0f, cy - 5.0f), ImVec2(cx - 3.0f, cy + 5.0f), ImVec2(cx + 4.0f, cy), hex(look::fg3));
  else
    dl->AddTriangleFilled(ImVec2(cx - 5.0f, cy - 3.0f), ImVec2(cx + 5.0f, cy - 3.0f), ImVec2(cx, cy + 4.0f), hex(look::fg3));
  ImGui::PushFont(g_fonts.bold, 13.0f);
  const std::string title = "Scenes  " + std::to_string(scenes.size());
  dl->AddText(ImVec2(at.x + 22.0f, cy - text_size(title.c_str()).y * 0.5f), hex(look::fg2), title.c_str());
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

  std::string menu_scene, menu_placement;
  if (!outliner_closed_[3]) {
    const auto row = [&](const std::string &key, const std::string &label, float indent, bool selected, bool dim, const std::string &mark) {
      ImGui::PushID(key.c_str());
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float rh = 28.0f;
      ImGui::InvisibleButton("##row", ImVec2(std::max(1.0f, row_w), rh));
      ui_mark(mark);
      const bool hot = ImGui::IsItemHovered();
      if (selected)
        dl->AddRectFilled(ImVec2(p.x + indent - 8.0f, p.y), ImVec2(p.x + row_w, p.y + rh), hex(look::accent, 46), 6.0f);
      else if (hot)
        dl->AddRectFilled(ImVec2(p.x + indent - 8.0f, p.y), ImVec2(p.x + row_w, p.y + rh), hex(look::raised, 150), 6.0f);
      ImGui::PushFont(g_fonts.ui, 14.0f);
      const std::string shown = ellipsize(label, row_w - indent - 8.0f);
      dl->AddText(ImVec2(p.x + indent, p.y + rh * 0.5f - text_size(shown.c_str()).y * 0.5f), hex(selected ? look::fg : dim ? look::fg3 : look::fg2), shown.c_str());
      ImGui::PopFont();
      ImGui::PopID();
      return hot;
    };
    if (row("lineup", "Cast lineup", 22.0f, world_scene_.empty(), true, "outliner_scene:Cast_lineup")) {
      ImGui::SetTooltip("Every entry with a 3D model side by side, to compare sizes");
    }
    if (ImGui::IsItemClicked())
      world_open_scene("");
    for (const auto &[id, scene] : scenes) {
      const std::string name = scene->value("name", id);
      const bool open = id == world_scene_;
      if (row(id, name, 22.0f, open && selected_placement_.empty() && !cast_editing_, false, "outliner_scene:" + mark_of(name)))
        ImGui::SetTooltip("%s. Click to open it in the viewport; right-click for more.", name.c_str());
      if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        world_open_scene(id);
        selected_placement_.clear();
        selected_entity_.clear();
        cast_editing_ = false;
        clear_pick();
      }
      if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
        menu_scene = id;
      if (!open)
        continue;
      const auto placed = placement_names(*scene, cast);
      for (const auto &[pid, label] : placed) {
        if (row(pid, label, 40.0f, pid == selected_placement_, false, "outliner_placement:" + mark_of(label)))
          ImGui::SetTooltip("%s in %s. Click to select it; right-click for more.", label.c_str(), name.c_str());
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
          const std::string entry = object_in(object_in(*scene, "placements"), pid.c_str()).value("entry", std::string());
          world_select(entry);
          selected_placement_ = pid;
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
          menu_placement = pid;
      }
      if (placed.empty()) {
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::SameLine(40.0f);
        ImGui::TextColored(hexv(look::fg3), "Nothing placed yet");
      }
    }
  }
  ImGui::PopID();
  ImGui::Dummy(ImVec2(0.0f, 6.0f));

  if (!menu_scene.empty())
    ImGui::OpenPopup("##scene_menu");
  if (ImGui::BeginPopup("##scene_menu")) {
    const std::string id = world_scene_;
    if (menu_item("Add a shot") && !id.empty())
      pending_ = [this, id] {
        json made;
        if (rpc("shot.create", {{"project", project_path_}, {"scene", id}}, made)) {
          refresh();
          say("Added \"" + made.value("name", std::string()) + "\". Shots are framed in the Shot workspace (coming next).", false, true);
        }
      };
    if (menu_item("Delete the scene") && !id.empty())
      pending_ = [this, id] {
        const std::string name = object_in(object_in(doc_, "scenes"), id.c_str()).value("name", id);
        json done;
        if (rpc("scene.delete", {{"project", project_path_}, {"scene", id}}, done)) {
          world_open_scene("");
          refresh();
          say("Took the scene \"" + name + "\" out (its shots too). Ctrl+Z brings it back.", false, true);
        }
      };
    ImGui::EndPopup();
  }
  if (!menu_placement.empty())
    ImGui::OpenPopup("##placement_menu");
  if (ImGui::BeginPopup("##placement_menu")) {
    if (menu_item("Take out of the scene", "Del"))
      pending_ = [this] { world_unplace(); };
    if (menu_item("Place another") && !selected_entity_.empty()) {
      const std::string entry = selected_entity_;
      pending_ = [this, entry] { world_place(entry, nullptr); };
    }
    ImGui::EndPopup();
  }
}

// Properties of a placement: where it stands and which way it faces, typed or dragged.
void App::draw_placement_form() {
  const json &scene = object_in(object_in(doc_, "scenes"), world_scene_.c_str());
  const json &placement = object_in(object_in(scene, "placements"), selected_placement_.c_str());
  if (placement.empty())
    return;
  const json &entry = object_in(object_in(doc_, "cast"), placement.value("entry", std::string()).c_str());
  const bool person = entry.value("kind", std::string("character")) == "character";
  const bool moves = atm::gen::placement_moves(placement), end = moves && place_end_;
  const json shown = atm::gen::placement_at(scene, placement, end ? 1.0 : 0.0); // the end the fields edit
  if (!place_form_active_) {
    const json pos = shown.value("position", json::array({0.0, 0.0, 0.0}));
    for (int i = 0; i < 3; ++i)
      place_edit_[i] = pos.is_array() && pos.size() == 3 && pos[size_t(i)].is_number() ? pos[size_t(i)].get<float>() : 0.0f;
    place_edit_[3] = shown.value("turn", 0.0f);
  }
  section_label(("IN " + scene.value("name", world_scene_)).c_str());
  // Where a person goes in the scene's action (Step 10): Add, then Start / End (which one the fields and the handle edit), Stays here.
  if (person && !moves) {
    if (soft_button("place_add_end", "Add where they go", ImVec2(0.0f, 28.0f)))
      pending_ = [this, pid = selected_placement_, placement] {
        const json at = placement.value("position", json::array({0.0, 0.0, 0.0}));
        const double turn = placement.value("turn", 0.0) * 3.14159265358979 / 180.0;
        const json there = {round_to(float(at[0].get<double>() + 2.0 * std::sin(turn)), 0.001), at[1], round_to(float(at[2].get<double>() + 2.0 * std::cos(turn)), 0.001)};
        place_end_ = true;
        world_scene_update({{"move", json::array({{{"placement", pid}, {"end", {{"position", there}}}}})}}, "end");
        say("Now they walk 2 m ahead during the scene's action: this is where they end. Move it, turn it, give it a pose; Start goes back.", false, true);
      };
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Give them a place to end: they walk there in the scene's action, every shot showing its part of it");
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
  } else if (moves) {
    if (soft_button("place_start", "Start", ImVec2(70.0f, 28.0f), true, !end)) {
      place_end_ = false;
      place_form_active_ = false;
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (soft_button("place_end", "End", ImVec2(70.0f, 28.0f), true, end)) {
      place_end_ = true;
      place_form_active_ = false;
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (soft_button("place_remove_end", "Stays here", ImVec2(0.0f, 28.0f)))
      pending_ = [this, pid = selected_placement_] {
        place_end_ = false;
        world_scene_update({{"move", json::array({{{"placement", pid}, {"end", nullptr}}})}}, "end");
        say("They stay where they start. Ctrl+Z brings the walk back.", false, true);
      };
    // The action in words, as the scene's first shot (or a camera in front) sees all of it in 5 s.
    json whole = json::object();
    for (const std::string &hid : atm::gen::shots_in_order(scene)) {
      whole["camera"] = object_in(object_in(scene, "shots"), hid.c_str()).value("camera", json::object());
      break;
    }
    if (!whole.contains("camera"))
      whole["camera"] = atm::gen::default_camera();
    const std::string words = atm::gen::action_words(scene, whole, object_in(doc_, "cast"), 5.0);
    if (!words.empty()) {
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextColored(hexv(look::fg2), "%s", words.c_str());
      ImGui::PopTextWrapPos();
      ui_mark("place_action_words");
    }
    ImGui::TextColored(hexv(look::fg3), "Editing where they %s", end ? "end" : "start");
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
  }
  // An edit of the end goes to {end: ...}; of the start to the placement itself.
  const auto edit = [this, end](const std::string &pid, json fields, const char *what) {
    json m = {{"placement", pid}};
    if (end)
      m["end"] = std::move(fields);
    else
      m.update(fields);
    world_scene_update({{"move", json::array({m})}}, what);
  };
  bool active = false;
  ImGui::TextColored(hexv(look::fg3), "Position (m)");
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::DragFloat3("##place_position", place_edit_, 0.01f, -1000.0f, 1000.0f, "%.2f");
  ui_mark("field:place_position");
  active = active || ImGui::IsItemActive();
  if (ImGui::IsItemDeactivatedAfterEdit())
    pending_ = [edit, pid = selected_placement_, x = place_edit_[0], y = place_edit_[1], z = place_edit_[2]] {
      edit(pid, {{"position", {round_to(x, 0.001), round_to(y, 0.001), round_to(z, 0.001)}}}, "move");
    };
  ImGui::TextColored(hexv(look::fg3), "Turn (degrees; 0 faces the default camera)");
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::DragFloat("##place_turn", &place_edit_[3], 1.0f, -360.0f, 360.0f, "%.1f");
  ui_mark("field:place_turn");
  active = active || ImGui::IsItemActive();
  if (ImGui::IsItemDeactivatedAfterEdit())
    pending_ = [edit, pid = selected_placement_, t = place_edit_[3]] { edit(pid, {{"turn", round_to(t, 0.1)}}, "turn"); };
  place_form_active_ = active;
  // A person's pose: their stand-in takes it, and the framing words of a shot say it.
  if (person) {
    ImGui::TextColored(hexv(look::fg3), "Pose");
    const std::string pose = end ? placement["end"].value("pose", placement.value("pose", std::string("standing"))) : placement.value("pose", std::string("standing"));
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##place_pose", atm::gen::pose_label(pose).c_str())) {
      for (const std::string_view one : atm::gen::kPoses) {
        if (ImGui::Selectable(atm::gen::pose_label(one).c_str(), pose == one) && pose != one)
          pending_ = [edit, pid = selected_placement_, v = std::string(one)] { edit(pid, {{"pose", v}}, "pose"); };
        ui_mark("place_pose:" + std::string(one));
      }
      ImGui::EndCombo();
    }
    ui_mark("field:place_pose");
    if (ImGui::IsItemHovered() && !atm::gen::uses_stand_in(entry))
      ImGui::SetTooltip("The words of a shot say the pose; a model of its own is drawn as it is.");
    if (moves)
      draw_placement_path(placement);
    draw_placement_hands(scene, placement, moves);
  }
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  if (soft_button("place_remove", "Take out of the scene", ImVec2(0.0f, 28.0f)))
    pending_ = [this] { world_unplace(); };
  ImGui::Dummy(ImVec2(0.0f, 10.0f));
}

// The points a person walks through on the way to their end (Step 13): each typed in or dragged, taken away; one more in the middle of
// the last leg. Each change is a scene.update (one Undo).
void App::draw_placement_path(const json &placement) {
  const json via = placement["end"].value("via", json::array());
  if (!via_active_ || via_edit_.size() != via.size()) {
    via_edit_.clear();
    for (const json &v : via)
      if (v.is_array() && v.size() == 3)
        via_edit_.push_back({v[0].get<float>(), v[1].get<float>(), v[2].get<float>()});
  }
  const auto send = [this, pid = selected_placement_](json points) {
    pending_ = [this, pid, points] {
      world_scene_update({{"move", json::array({{{"placement", pid}, {"end", {{"via", points.empty() ? json(nullptr) : points}}}}})}}, "via");
    };
  };
  const auto as_json = [this] {
    json out = json::array();
    for (const auto &v : via_edit_)
      out.push_back({round_to(v[0], 0.001), round_to(v[1], 0.001), round_to(v[2], 0.001)});
    return out;
  };
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  ImGui::TextColored(hexv(look::fg3), "On the way (points they walk through, in order)");
  bool active = false;
  for (size_t i = 0; i < via_edit_.size(); ++i) {
    ImGui::PushID(int(i));
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 34.0f);
    ImGui::DragFloat3("##via", via_edit_[i].data(), 0.01f, -1000.0f, 1000.0f, "%.2f");
    ui_mark("field:place_via:" + std::to_string(i));
    active = active || ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit())
      send(as_json());
    ImGui::SameLine(0.0f, 4.0f);
    if (soft_button(("place_via_remove:" + std::to_string(i)).c_str(), "x", ImVec2(30.0f, ImGui::GetFrameHeight()))) {
      json points = as_json();
      points.erase(points.begin() + long(i));
      send(points);
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Take this point away");
    ImGui::PopID();
  }
  via_active_ = active;
  if (via_edit_.size() < 8 && soft_button("place_add_via", "Add a point on the way", ImVec2(0.0f, 26.0f))) {
    // In the middle of the last leg: from the last point (or the start) to the end.
    const json from = via.empty() ? placement.value("position", json::array({0.0, 0.0, 0.0})) : via.back();
    const json to = placement["end"].value("position", placement.value("position", json::array({0.0, 0.0, 0.0})));
    json points = as_json();
    points.push_back({round_to(float((from[0].get<double>() + to[0].get<double>()) * 0.5), 0.001), 0.0,
                      round_to(float((from[2].get<double>() + to[2].get<double>()) * 0.5), 0.001)});
    send(points);
    say("A point on the way, in the middle of the last part of the walk: move it to walk round something.", false, true);
  }
}

// What a person has in the hand (Step 13): a thing held from the start, one picked up on the way, and what they do with it at the end.
void App::draw_placement_hands(const json &scene, const json &placement, bool moves) {
  const json &cast = object_in(doc_, "cast");
  std::vector<std::pair<std::string, std::string>> things, people; // placement, name
  for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p) {
    const json &e = object_in(cast, p->value("entry", std::string()).c_str());
    const std::string kind = e.value("kind", std::string("character")), name = e.value("name", p.key());
    if (kind == "prop")
      things.emplace_back(p.key(), name);
    else if (kind == "character" && p.key() != selected_placement_)
      people.emplace_back(p.key(), name);
  }
  const auto name_of = [](const std::vector<std::pair<std::string, std::string>> &list, const std::string &pid) {
    for (const auto &[id, name] : list)
      if (id == pid)
        return name;
    return std::string("Nothing");
  };
  const json end = placement.value("end", json());
  const std::string holds = placement.value("holds", json()).is_string() ? placement["holds"].get<std::string>() : std::string();
  const std::string take = end.is_object() && end.value("take", json()).is_string() ? end["take"].get<std::string>() : std::string();
  const json leave = end.is_object() ? end.value("leave", json()) : json();
  const auto move = [this, pid = selected_placement_](json m, const char *what) {
    m["placement"] = pid;
    pending_ = [this, m, what] { world_scene_update({{"move", json::array({m})}}, what); };
  };
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  ImGui::TextColored(hexv(look::fg3), "In the hand");
  if (things.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::fg3), "Place a thing in the scene (a cup, a bag) to give it to someone.");
    ImGui::PopTextWrapPos();
    return;
  }
  const float label_w = 92.0f;
  // Holds from the start; picking one takes away a thing picked up on the way (one thing at a time).
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(hexv(look::fg2), "Holds");
  ImGui::SameLine(label_w);
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##place_holds", name_of(things, holds).c_str())) {
    if (ImGui::Selectable("Nothing", holds.empty()) && !holds.empty())
      move({{"holds", nullptr}}, "holds");
    ui_mark("place_holds_pick:Nothing");
    for (const auto &[pid, name] : things) {
      if (ImGui::Selectable(name.c_str(), pid == holds) && pid != holds) {
        json m = {{"holds", pid}};
        if (!take.empty())
          m["end"] = {{"take", nullptr}};
        move(m, "holds");
      }
      ui_mark("place_holds_pick:" + name);
    }
    ImGui::EndCombo();
  }
  ui_mark("field:place_holds");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("A thing in the right hand from the start of the scene's action");
  if (!moves) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::fg3), "Add where they go to pick something up on the way, put it down or hand it over.");
    ImGui::PopTextWrapPos();
    return;
  }
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(hexv(look::fg2), "Picks up");
  ImGui::SameLine(label_w);
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##place_take", name_of(things, take).c_str())) {
    if (ImGui::Selectable("Nothing", take.empty()) && !take.empty())
      move({{"end", {{"take", nullptr}}}}, "take");
    ui_mark("place_take_pick:Nothing");
    for (const auto &[pid, name] : things) {
      if (ImGui::Selectable(name.c_str(), pid == take) && pid != take) {
        json m = {{"end", {{"take", pid}}}};
        if (!holds.empty())
          m["holds"] = nullptr;
        move(m, "take");
      }
      ui_mark("place_take_pick:" + name);
    }
    ImGui::EndCombo();
  }
  ui_mark("field:place_take");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("A thing they pick up on the way, where their path passes within a metre of it");
  if (holds.empty() && take.empty())
    return;
  const std::string give = leave.is_object() ? leave.value("give", std::string()) : std::string();
  const std::string shown = leave == "put" ? "Puts it down" : !give.empty() ? "Hands it to " + name_of(people, give) : "Keeps it";
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(hexv(look::fg2), "At the end");
  ImGui::SameLine(label_w);
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##place_leave", shown.c_str())) {
    if (ImGui::Selectable("Keeps it", leave.is_null()) && !leave.is_null())
      move({{"end", {{"leave", nullptr}}}}, "leave");
    ui_mark("place_leave_pick:Keeps it");
    if (ImGui::Selectable("Puts it down", leave == "put") && leave != "put")
      move({{"end", {{"leave", "put"}}}}, "leave");
    ui_mark("place_leave_pick:Puts it down");
    for (const auto &[pid, name] : people) {
      if (ImGui::Selectable(("Hands it to " + name).c_str(), pid == give) && pid != give)
        move({{"end", {{"leave", {{"give", pid}}}}}}, "leave");
      ui_mark("place_leave_pick:" + name);
    }
    ImGui::EndCombo();
  }
  ui_mark("field:place_leave");
}

std::vector<std::array<float, 6>> App::talk_lines(const json &scene, double t) const {
  std::vector<std::array<float, 6>> out;
  if (!scene.value("lines", json()).is_array())
    return out;
  const json &cast = object_in(doc_, "cast"), &placements = object_in(scene, "placements");
  std::vector<std::pair<std::string, std::string>> pairs;
  for (const json &line : scene["lines"]) {
    const std::string who = line.value("who", std::string()), to = atm::gen::listener_of(scene, cast, line, t);
    if (who.empty() || to.empty() || !placements.contains(who) || !placements.contains(to))
      continue;
    if (std::find(pairs.begin(), pairs.end(), std::make_pair(who, to)) != pairs.end() ||
        std::find(pairs.begin(), pairs.end(), std::make_pair(to, who)) != pairs.end())
      continue;
    pairs.emplace_back(who, to);
    const json a = atm::gen::placement_at(scene, placements[who], t)["position"], b = atm::gen::placement_at(scene, placements[to], t)["position"];
    out.push_back({a[0].get<float>(), 0.0f, a[2].get<float>(), b[0].get<float>(), 0.0f, b[2].get<float>()});
  }
  return out;
}

// The scene's lines (Step 11): who says each, the words, the tone and to whom, in order; added, moved up or down, taken away. Each change
// is a scene.update (one Undo); a shot says the ones it carries (the Shot panel).
void App::draw_scene_lines(const json &scene) {
  const json &cast = object_in(doc_, "cast");
  std::vector<std::pair<std::string, std::string>> people; // placement, name
  for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p) {
    const json &entry = object_in(cast, p->value("entry", std::string()).c_str());
    if (!entry.empty() && entry.value("kind", std::string("character")) == "character")
      people.emplace_back(p.key(), entry.value("name", p.key()));
  }
  const auto name_of = [&](const std::string &pid) {
    for (const auto &[id, name] : people)
      if (id == pid)
        return name;
    return std::string("?");
  };
  ImGui::Dummy(ImVec2(0.0f, 6.0f));
  ImGui::TextColored(hexv(look::fg3), "Lines (what they say, in order)");
  if (people.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::fg3), "Place people in the scene to give them lines.");
    ImGui::PopTextWrapPos();
    return;
  }
  const json lines = scene.value("lines", json()).is_array() ? scene["lines"] : json::array();
  const auto update = [this](json params) { pending_ = [this, params] { world_scene_update(params, "lines"); }; };
  const float w = ImGui::GetContentRegionAvail().x;
  for (size_t i = 0; i < lines.size(); ++i) {
    const json &line = lines[i];
    const std::string id = line.value("id", std::string()), who = line.value("who", std::string()), n = std::to_string(i);
    ImGui::PushID(id.c_str());
    ImGui::SetNextItemWidth(w * 0.42f);
    if (ImGui::BeginCombo("##who", name_of(who).c_str())) {
      for (const auto &[pid, name] : people) {
        if (ImGui::Selectable(name.c_str(), pid == who) && pid != who)
          update({{"update_line", json::array({{{"line", id}, {"who", pid}}})}});
        ui_mark("line_who_pick:" + n + ":" + name);
      }
      ImGui::EndCombo();
    }
    ui_mark("line_who:" + n);
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::TextColored(hexv(look::fg3), "to");
    ImGui::SameLine(0.0f, 6.0f);
    const std::string to = line.value("to", std::string()), heard = atm::gen::listener_of(scene, cast, line);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##to", to.empty() ? (heard.empty() ? "nobody" : (name_of(heard) + " (faced)").c_str()) : name_of(to).c_str())) {
      if (ImGui::Selectable("Whoever they face", to.empty()) && !to.empty())
        update({{"update_line", json::array({{{"line", id}, {"to", nullptr}}})}});
      for (const auto &[pid, name] : people)
        if (pid != who) {
          if (ImGui::Selectable(name.c_str(), pid == to) && pid != to)
            update({{"update_line", json::array({{{"line", id}, {"to", pid}}})}});
          ui_mark("line_to_pick:" + n + ":" + name);
        }
      ImGui::EndCombo();
    }
    ui_mark("line_to:" + n);
    // The words and the tone, typed in; sent when the field is left.
    auto &text = line_text_buf_[id];
    if (line_text_active_ != id)
      std::snprintf(text.data(), text.size(), "%s", line.value("text", std::string()).c_str());
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##text", "What they say", text.data(), text.size());
    ui_mark("field:line_text:" + n);
    if (ImGui::IsItemActive())
      line_text_active_ = id;
    else if (line_text_active_ == id)
      line_text_active_.clear();
    if (ImGui::IsItemDeactivatedAfterEdit() && text[0] && line.value("text", std::string()) != text.data())
      update({{"update_line", json::array({{{"line", id}, {"text", std::string(text.data())}}})}});
    auto &tone = line_tone_buf_[id];
    if (line_tone_active_ != id)
      std::snprintf(tone.data(), tone.size(), "%s", line.value("tone", std::string()).c_str());
    ImGui::SetNextItemWidth(std::max(60.0f, w - 3.0f * 34.0f - 12.0f));
    ImGui::InputTextWithHint("##tone", "Tone (quiet, warm, angry...)", tone.data(), tone.size());
    ui_mark("field:line_tone:" + n);
    if (ImGui::IsItemActive())
      line_tone_active_ = id;
    else if (line_tone_active_ == id)
      line_tone_active_.clear();
    if (ImGui::IsItemDeactivatedAfterEdit() && line.value("tone", std::string()) != tone.data())
      update({{"update_line", json::array({{{"line", id}, {"tone", tone[0] ? json(std::string(tone.data())) : json(nullptr)}}})}});
    ImGui::SameLine(0.0f, 4.0f);
    if (soft_button(("line_up:" + n).c_str(), "Up", ImVec2(30.0f, ImGui::GetFrameHeight()), i > 0))
      update({{"move_line", json::array({{{"line", id}, {"index", int(i) - 1}}})}});
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Said earlier");
    ImGui::SameLine(0.0f, 4.0f);
    if (soft_button(("line_down:" + n).c_str(), "Dn", ImVec2(30.0f, ImGui::GetFrameHeight()), i + 1 < lines.size()))
      update({{"move_line", json::array({{{"line", id}, {"index", int(i) + 1}}})}});
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Said later");
    ImGui::SameLine(0.0f, 4.0f);
    if (soft_button(("line_remove:" + n).c_str(), "x", ImVec2(30.0f, ImGui::GetFrameHeight())))
      update({{"remove_line", json::array({id})}});
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Take the line away (from its shots too)");
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    ImGui::PopID();
  }
  // A new line: said by the one who did not say the last line (a conversation goes back and forth).
  if (soft_button("line_add", "Add a line", ImVec2(0.0f, 26.0f))) {
    std::string who = people.front().first;
    if (!lines.empty())
      for (const auto &[pid, name] : people)
        if (pid != lines.back().value("who", std::string())) {
          who = pid;
          break;
        }
    update({{"add_line", json::array({{{"who", who}, {"text", "..."}}})}});
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Then write the words; tick it in a shot (the Shot panel) to have it said there");
}

// Properties of the open scene when nothing in it is selected: its name, its set, and what it holds.
void App::draw_scene_form() {
  const json &scene = object_in(object_in(doc_, "scenes"), world_scene_.c_str());
  const json &cast = object_in(doc_, "cast");
  ImGui::PushFont(g_fonts.bold, 15.0f);
  ImGui::TextUnformatted("Scene");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  if (!scene_name_active_)
    std::snprintf(scene_name_buf_, sizeof scene_name_buf_, "%s", scene.value("name", std::string()).c_str());
  ImGui::TextColored(hexv(look::fg3), "Name");
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::InputText("##scene_name", scene_name_buf_, sizeof scene_name_buf_);
  ui_mark("field:scene_name");
  scene_name_active_ = ImGui::IsItemActive();
  if (ImGui::IsItemDeactivatedAfterEdit() && scene_name_buf_[0])
    pending_ = [this, name = std::string(scene_name_buf_)] { world_scene_update({{"name", name}}, "rename"); };

  ImGui::Dummy(ImVec2(0.0f, 6.0f));
  ImGui::TextColored(hexv(look::fg3), "Set (a place of the cast, drawn around everything)");
  const std::string set = scene.value("set", json()).is_string() ? scene["set"].get<std::string>() : std::string();
  const std::string set_name = set.empty() ? std::string("None") : object_in(cast, set.c_str()).value("name", set);
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##scene_set", set_name.c_str())) {
    if (ImGui::Selectable("None", set.empty()) && !set.empty())
      pending_ = [this] { world_scene_update({{"set", nullptr}}, "set"); };
    for (auto it = cast.begin(); it != cast.end(); ++it)
      if (it->is_object() && it->value("kind", std::string()) == "location") {
        const std::string name = it->value("name", it.key());
        if (ImGui::Selectable(name.c_str(), it.key() == set) && it.key() != set)
          pending_ = [this, id = it.key()] { world_scene_update({{"set", id}}, "set"); };
      }
    ImGui::EndCombo();
  }
  ui_mark("field:scene_set");

  ImGui::Dummy(ImVec2(0.0f, 8.0f));
  const size_t placed = object_in(scene, "placements").size(), shots = object_in(scene, "shots").size();
  ImGui::TextColored(hexv(look::fg2), "%zu placed, %zu %s", placed, shots, shots == 1 ? "shot" : "shots");
  bool any_moves = false;
  for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p)
    any_moves = any_moves || atm::gen::placement_moves(*p);
  if (any_moves) { // the scene's action: a slider and Play over all of it (each shot shows its part)
    ImGui::Dummy(ImVec2(0.0f, 6.0f));
    ImGui::TextColored(hexv(look::fg3), "The scene's action");
    if (soft_button("world_action_play", world_play_from_ >= 0.0 ? "Stop" : "Play", ImVec2(60.0f, 24.0f)))
      world_play_from_ = world_play_from_ >= 0.0 ? -1.0 : ImGui::GetTime();
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##world_action_t", &world_action_t_, 0.0f, 1.0f, ""))
      world_play_from_ = -1.0;
    ui_mark("field:world_action_t");
  }
  draw_scene_lines(scene);
  if (shots > 0) {
    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    draw_scene_generate(world_scene_, "scene_generate");
  }
  panel_hint("Where the cast stands in this scene; every shot of it shows the same blocking. Drag an entry from the Outliner into the "
             "viewport to place it; select it and use W (move), E (turn) or R (scale), with Ctrl to snap.");
}

} // namespace atm::editor
