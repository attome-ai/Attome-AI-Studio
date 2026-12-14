// The World workspace: the project's scenes and cast (characters, places, props) as an Outliner, the 3D viewport (and the selected
// entry's pictures) in the middle and Properties on the right (docs/plans/world-and-3d-workspace.md). Every change is one of the
// engine's character.* or scene.* Tools; the selection (selected_entity_) is the same as the Cast panel's. Scenes: app_scenes.cpp.
#include "app_support.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <imgui.h>
#include <imgui_internal.h>
#include "atm/base/profiler.hpp"
#include "atm/gen/cast.hpp"
#include "thumbs.hpp"
#include "uidriver.hpp"
#include "viewport.hpp"

namespace atm::editor {

namespace {

const char *const kKinds[] = {"character", "location", "prop"};
const char *const kGroups[] = {"Characters", "Places", "Props"};
const char *const kOne[] = {"character", "place", "prop"};

int kind_of(const json &entry) {
  const std::string kind = entry.value("kind", std::string("character"));
  for (int i = 0; i < 3; ++i)
    if (kind == kKinds[i])
      return i;
  return 0;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

struct Picture {
  std::string path, label;
};

// The reference pictures of an entry, resolved against the project's folder, with their labels ("face").
std::vector<Picture> pictures_of(const json &entry, const std::string &project) {
  std::vector<Picture> out;
  const json refs = entry.value("references", json::array());
  if (!refs.is_array())
    return out;
  for (const json &r : refs) {
    const std::string rel = r.is_string() ? r.get<std::string>() : r.is_object() ? r.value("path", std::string()) : std::string();
    if (rel.empty())
      continue;
    const fs::path raw(std::u8string(rel.begin(), rel.end()));
    out.push_back({(raw.is_absolute() ? raw : fs::path(std::u8string(project.begin(), project.end())) / raw).string(),
                   r.is_object() ? r.value("label", std::string()) : std::string()});
  }
  return out;
}

// A texture drawn to fill the box [p, q] (cover) or to fit inside it (contain), with rounded corners.
void draw_texture(ImDrawList *dl, SDL_Texture *tex, ImVec2 p, ImVec2 q, bool cover, float rounding) {
  float tw = 0.0f, th = 0.0f;
  SDL_GetTextureSize(tex, &tw, &th);
  if (tw <= 0.0f || th <= 0.0f)
    return;
  const float w = q.x - p.x, h = q.y - p.y;
  const ImTextureID id = ImTextureID(reinterpret_cast<intptr_t>(tex));
  if (cover) {
    const float fit = std::max(w / tw, h / th), vw = w / (tw * fit), vh = h / (th * fit);
    dl->AddImageRounded(id, p, q, ImVec2((1.0f - vw) * 0.5f, (1.0f - vh) * 0.3f), ImVec2((1.0f + vw) * 0.5f, (1.0f - vh) * 0.3f + vh), IM_COL32_WHITE, rounding);
    return;
  }
  const float fit = std::min(w / tw, h / th), dw = tw * fit, dh = th * fit;
  const ImVec2 a(p.x + (w - dw) * 0.5f, p.y + (h - dh) * 0.5f);
  dl->AddImageRounded(id, a, ImVec2(a.x + dw, a.y + dh), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), IM_COL32_WHITE, rounding);
}

std::string clock_of(double seconds) {
  char text[32];
  const int s = int(seconds);
  std::snprintf(text, sizeof text, "%d:%02d", s / 60, s % 60);
  return text;
}

} // namespace

void App::draw_world() {
  ATM_PROFILE_SCOPE("ui.world");
  const json &cast = object_in(doc_, "cast");
  if (!selected_entity_.empty() && !cast.contains(selected_entity_)) { // gone (an Undo, another session)
    selected_entity_.clear();
    cast_editing_ = false;
    if (pick_.kind == "cast")
      clear_pick();
  }
  const json &scenes = object_in(doc_, "scenes");
  if (!world_scene_.empty() && !scenes.contains(world_scene_)) // gone (an Undo)
    world_open_scene("");
  if (!selected_placement_.empty() &&
      (world_scene_.empty() || !object_in(object_in(scenes, world_scene_.c_str()), "placements").contains(selected_placement_)))
    selected_placement_.clear();
  world_dock_ = ImHashStr("attome.workspace.world.2"); // .2: the Viewport joined the layout
  ImGui::DockSpaceOverViewport(world_dock_, ImGui::GetMainViewport());
  if (!world_layout_done_)
    build_layout_world(world_dock_);
  draw_outliner();
  draw_asset_view();
  draw_viewport();
  draw_world_properties();
}

void App::build_layout_world(unsigned dock_id, bool force) {
  world_layout_done_ = true;
  if (!force && ImGui::DockBuilderGetNode(dock_id) && ImGui::DockBuilderGetNode(dock_id)->IsSplitNode())
    return; // a saved layout was loaded
  ImGui::DockBuilderRemoveNode(dock_id);
  ImGui::DockBuilderAddNode(dock_id, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dock_id, ImGui::GetMainViewport()->WorkSize);
  // The side panels keep the width in layout points they have in a window 1600 points wide, as in the Edit workspace.
  const float width = std::max(1.0f, ImGui::GetMainViewport()->WorkSize.x);
  const float left_share = std::clamp(0.20f * 1600.0f / width, 0.18f, 0.32f);
  const float right_share = std::clamp(0.24f * 1600.0f * (1.0f - 0.20f) / (width * (1.0f - left_share)), 0.22f, 0.40f);
  ImGuiID left = 0, rest = 0, right = 0, center = 0;
  ImGui::DockBuilderSplitNode(dock_id, ImGuiDir_Left, left_share, &left, &rest);
  ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, right_share, &right, &center);
  ImGui::DockBuilderDockWindow("Outliner", left);
  ImGui::DockBuilderDockWindow("Asset", center);
  ImGui::DockBuilderDockWindow("Viewport", center); // in front; the pictures are a tab behind it
  ImGui::DockBuilderDockWindow("Properties", right);
  ImGui::DockBuilderFinish(dock_id);
  if (ImGuiDockNode *node = ImGui::DockBuilderGetNode(center))
    node->SelectedTabId = ImHashStr("Viewport");
  for (const ImGuiID id : {left, right}) // one window in each: they draw their own header
    if (ImGuiDockNode *node = ImGui::DockBuilderGetNode(id))
      node->SetLocalFlags(node->LocalFlags | ImGuiDockNodeFlags_HiddenTabBar);
}

void App::world_select(const std::string &id) {
  cast_open(id);
  set_pick("cast", id);
}

void App::world_delete_entity() {
  const json &cast = object_in(doc_, "cast");
  if (selected_entity_.empty() || !cast.contains(selected_entity_))
    return;
  const std::string name = cast[selected_entity_].value("name", selected_entity_);
  if (!cast_delete())
    return; // the engine said why
  clear_pick();
  say("Took \"" + name + "\" out of the cast.", false, true);
}

bool App::entity_lit(const ClipUi &c) const {
  return !selected_entity_.empty() && pick_.kind == "cast" && pick_.id == selected_entity_ &&
         std::find(c.cast.begin(), c.cast.end(), selected_entity_) != c.cast.end();
}

// ---- the Outliner: the cast as a tree of Characters, Places and Props ----------------------------------------------------------------

void App::draw_outliner() {
  ATM_PROFILE_SCOPE("ui.outliner");
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::panel));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 12.0f));
  ImGui::Begin("Outliner", nullptr, ImGuiWindowFlags_NoTitleBar);
  solo_panel();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  outliner_focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

  ImGui::PushFont(g_fonts.bold, 15.0f);
  ImGui::TextUnformatted("Outliner");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0.0f, 2.0f));
  ImGui::SetNextItemWidth(-1.0f);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, hexv(look::raised));
  ImGui::InputTextWithHint("##outliner_filter", "Filter by name", outliner_filter_, sizeof outliner_filter_);
  ImGui::PopStyleColor();
  ui_mark("field:outliner_filter");
  ImGui::Dummy(ImVec2(0.0f, 4.0f));
  const std::string filter = lower(outliner_filter_);

  const json &cast = object_in(doc_, "cast");
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const float row_w = ImGui::GetContentRegionAvail().x;
  draw_outliner_scenes(dl, row_w);
  std::string menu_for; // the entry whose right-click menu was asked for this frame
  for (int k = 0; k < 3; ++k) {
    std::vector<std::pair<std::string, const json *>> rows;
    for (auto it = cast.begin(); it != cast.end(); ++it)
      if (it->is_object() && kind_of(*it) == k && (filter.empty() || lower(it->value("name", it.key())).find(filter) != std::string::npos))
        rows.emplace_back(it.key(), &*it);
    std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return lower(a.second->value("name", a.first)) < lower(b.second->value("name", b.first)); });

    // The group's row: a triangle that folds it, its name and count, and a + that adds an entry of its kind.
    ImGui::PushID(k);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float h = 28.0f;
    ImGui::InvisibleButton("##group", ImVec2(std::max(1.0f, row_w - 30.0f), h));
    ui_mark(std::string("outliner_group:") + kGroups[k]);
    if (ImGui::IsItemClicked())
      outliner_closed_[k] = !outliner_closed_[k];
    const bool group_hot = ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::InvisibleButton("##add", ImVec2(30.0f, h));
    ui_mark(std::string("button:outliner_new_") + kOne[k]);
    const bool add_hot = ImGui::IsItemHovered();
    if (add_hot)
      ImGui::SetTooltip("Add a %s", kOne[k]);
    if (ImGui::IsItemClicked()) {
      cast_new(k);
      set_pick("cast", "new");
      outliner_closed_[k] = false;
    }
    if (group_hot)
      dl->AddRectFilled(at, ImVec2(at.x + row_w - 30.0f, at.y + h), hex(look::raised, 120), 6.0f);
    const float cx = at.x + 10.0f, cy = at.y + h * 0.5f;
    if (outliner_closed_[k])
      dl->AddTriangleFilled(ImVec2(cx - 3.0f, cy - 5.0f), ImVec2(cx - 3.0f, cy + 5.0f), ImVec2(cx + 4.0f, cy), hex(look::fg3));
    else
      dl->AddTriangleFilled(ImVec2(cx - 5.0f, cy - 3.0f), ImVec2(cx + 5.0f, cy - 3.0f), ImVec2(cx, cy + 4.0f), hex(look::fg3));
    ImGui::PushFont(g_fonts.bold, 13.0f);
    const std::string title = std::string(kGroups[k]) + "  " + std::to_string(rows.size());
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

    if (!outliner_closed_[k]) {
      // An entry being made and not saved yet is shown where it will go.
      const bool making = cast_editing_ && selected_entity_.empty() && cast_kind_ == k;
      if (making) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(row_w, 30.0f));
        dl->AddRectFilled(p, ImVec2(p.x + row_w, p.y + 30.0f), hex(look::accent, 40), 6.0f);
        const std::string label = std::string("New ") + kOne[k] + " (not saved)";
        dl->AddText(ImVec2(p.x + 52.0f, p.y + 15.0f - text_size(label.c_str()).y * 0.5f), hex(look::fg3), label.c_str());
      }
      for (const auto &[id, entry] : rows) {
        const std::string name = entry->value("name", id);
        const std::string picture = cast_picture_of(*entry, project_path_);
        if (!picture.empty())
          thumbs_.request(picture);
        ImGui::PushID(id.c_str());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float rh = 34.0f;
        ImGui::InvisibleButton("##row", ImVec2(std::max(1.0f, row_w), rh));
        ui_mark("outliner:" + name);
        const bool hot = ImGui::IsItemHovered(), selected = id == selected_entity_;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
          world_select(id);
          selected_placement_.clear();
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
          menu_for = id;
        if (!world_scene_.empty() && ImGui::BeginDragDropSource()) { // into the viewport, to place it in the open scene
          ImGui::SetDragDropPayload("ATTOME_CAST", id.data(), id.size());
          ImGui::Text("Place %s", name.c_str());
          ImGui::EndDragDropSource();
        }
        if (hot)
          ImGui::SetTooltip("%s. Click to select it; right-click for more.", name.c_str());
        if (selected)
          dl->AddRectFilled(p, ImVec2(p.x + row_w, p.y + rh), hex(look::accent, 46), 6.0f);
        else if (hot)
          dl->AddRectFilled(p, ImVec2(p.x + row_w, p.y + rh), hex(look::raised, 150), 6.0f);
        // Its picture, small, or the icon of its kind.
        const ImVec2 a(p.x + 18.0f, p.y + 4.0f), b(a.x + 26.0f, a.y + 26.0f);
        const auto tex = thumb_tex_.find(picture);
        if (!picture.empty() && tex != thumb_tex_.end() && tex->second) {
          draw_texture(dl, tex->second, a, b, true, 5.0f);
        } else {
          dl->AddRectFilled(a, b, hex(look::raised), 5.0f);
          const std::string g = glyph(k == 0 ? icon::eye : k == 1 ? icon::video : icon::star);
          ImGui::PushFont(g_fonts.ui, 13.0f);
          const ImVec2 gs = text_size(g.c_str());
          dl->AddText(ImVec2(a.x + (26.0f - gs.x) * 0.5f, a.y + (26.0f - gs.y) * 0.5f), hex(look::fg3), g.c_str());
          ImGui::PopFont();
        }
        ImGui::PushFont(g_fonts.ui, 14.0f);
        const std::string shown = ellipsize(name, row_w - 64.0f);
        dl->AddText(ImVec2(p.x + 52.0f, p.y + rh * 0.5f - text_size(shown.c_str()).y * 0.5f), hex(selected ? look::fg : look::fg2), shown.c_str());
        ImGui::PopFont();
        ImGui::PopID();
      }
      if (rows.empty() && !making) {
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        ImGui::SameLine(22.0f);
        ImGui::TextColored(hexv(look::fg3), "%s", filter.empty() ? (std::string("No ") + kGroups[k]).c_str() : "None match");
      }
    }
    ImGui::PopID();
    ImGui::Dummy(ImVec2(0.0f, 6.0f));
  }

  if (!menu_for.empty())
    ImGui::OpenPopup("##outliner_menu");
  if (ImGui::BeginPopup("##outliner_menu")) {
    const std::string id = selected_entity_;
    const std::string name = cast.contains(id) ? cast[id].value("name", id) : id;
    if (!world_scene_.empty()) {
      const std::string scene = object_in(object_in(doc_, "scenes"), world_scene_.c_str()).value("name", world_scene_);
      if (menu_item("Place in " + scene) && !id.empty())
        pending_ = [this, id] { world_place(id, nullptr); };
    }
    if (menu_item("Add to the library") && !id.empty())
      pending_ = [this, id, name] {
        json result;
        if (rpc("library.add_character", {{"project", project_path_}, {"character", id}}, result)) {
          library_stale_ = true;
          say("\"" + name + "\" is in the library. Any project can use it.");
        }
      };
    if (menu_item("Delete", "Del") && !id.empty())
      pending_ = [this] { world_delete_entity(); };
    ImGui::EndPopup();
  }
  panel_hint("Scenes place the cast in 3D: open one, then drag a character, place or prop into the viewport. The cast is the people, places and "
             "things that must look and sound the same in every clip. Click one to select it; right-click for more; Delete takes it out (Ctrl+Z "
             "brings it back). Drop a picture file on the window to add it to the one selected, or to make a new one.");
  ImGui::End();
}

// ---- the asset view: the selected entry's pictures, large, and the clips that use it ----------------------------------------------------

void App::draw_asset_view() {
  ATM_PROFILE_SCOPE("ui.asset_view");
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::stage_b));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 16.0f));
  ImGui::Begin("Asset", nullptr, ImGuiWindowFlags_NoTitleBar);
  solo_panel();
  ui_mark_tab("Asset");
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();

  const json &cast = object_in(doc_, "cast");
  const auto centred = [](const char *text, uint32_t colour) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float wrap = std::min(avail.x, 420.0f);
    const ImVec2 ts = ImGui::CalcTextSize(text, nullptr, false, wrap);
    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + (avail.x - ts.x) * 0.5f, ImGui::GetCursorPosY() + std::max(0.0f, (avail.y - ts.y) * 0.4f)));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextColored(hexv(colour), "%s", text);
    ImGui::PopTextWrapPos();
  };
  if (selected_entity_.empty() || !cast.contains(selected_entity_)) {
    if (cast_editing_)
      centred("Name it in Properties and save it; then its pictures show here.", look::fg3);
    else if (cast.empty())
      centred("The cast is empty. Add a character, a place or a prop with + in the Outliner, or drop a picture file here to make one from it.", look::fg3);
    else
      centred("Select a character, place or prop in the Outliner to see its pictures and the clips that use it.", look::fg3);
    ImGui::End();
    return;
  }
  const json &entry = cast[selected_entity_];
  const int kind = kind_of(entry);
  const std::string name = entry.value("name", selected_entity_);

  ImGui::PushFont(g_fonts.bold, 22.0f);
  ImGui::TextUnformatted(name.c_str());
  ImGui::PopFont();
  ImGui::SameLine();
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6.0f);
  ImGui::TextColored(hexv(look::fg3), "%s", kind == 0 ? "Character" : kind == 1 ? "Place" : "Prop");
  const std::string look_words = entry.value("description", std::string());
  if (!look_words.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(hexv(look::fg2), "%s", look_words.c_str());
    ImGui::PopTextWrapPos();
  }
  ImGui::Dummy(ImVec2(0.0f, 8.0f));

  // The clips that use it, at the bottom; the pictures take the room above.
  std::vector<const ClipUi *> users;
  for (const TrackUi &t : tracks_)
    for (const ClipUi &c : t.clips)
      if (std::find(c.cast.begin(), c.cast.end(), selected_entity_) != c.cast.end())
        users.push_back(&c);
  std::sort(users.begin(), users.end(), [](const ClipUi *a, const ClipUi *b) { return a->start < b->start; });
  const float list_h = (users.empty() ? 70.0f : 104.0f) + 26.0f * float(std::min<size_t>(users.size(), 4)); // the label, the button and up to four rows

  const std::vector<Picture> pics = pictures_of(entry, project_path_);
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float area_h = std::max(120.0f, avail.y - list_h);
  ImDrawList *dl = ImGui::GetWindowDrawList();
  if (pics.empty()) {
    const ImVec2 p = ImGui::GetCursorScreenPos(), q(p.x + avail.x, p.y + area_h);
    dl->AddRectFilled(p, q, hex(look::stage_a), 10.0f);
    dl->AddRect(p, q, hex(look::line), 10.0f);
    const char *text = "No pictures yet. Add them in Properties, or drop picture files on the window.";
    const ImVec2 ts = text_size(text);
    dl->AddText(ImVec2(p.x + (avail.x - ts.x) * 0.5f, p.y + (area_h - ts.y) * 0.5f), hex(look::fg3), text);
    ImGui::Dummy(ImVec2(avail.x, area_h));
  } else {
    // The first picture large; the others in a column beside it.
    const float gap = 10.0f;
    const float side_w = pics.size() > 1 ? std::min(220.0f, avail.x * 0.25f) : 0.0f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const auto tile = [&](const Picture &pic, ImVec2 a, ImVec2 b, size_t i) {
      thumbs_.request_large(pic.path);
      thumbs_.request(pic.path);
      dl->AddRectFilled(a, b, hex(look::stage_a), 10.0f);
      auto tex = thumb_tex_.find(Thumbs::large_key(pic.path));
      if (tex == thumb_tex_.end() || !tex->second)
        tex = thumb_tex_.find(pic.path); // the poster frame until the large one is read
      if (tex != thumb_tex_.end() && tex->second)
        draw_texture(dl, tex->second, a, b, false, 8.0f);
      ImGui::SetCursorScreenPos(a);
      ImGui::InvisibleButton(("##pic" + std::to_string(i)).c_str(), ImVec2(std::max(1.0f, b.x - a.x), std::max(1.0f, b.y - a.y)));
      ui_mark("asset_picture:" + std::to_string(i + 1));
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", (pic.label.empty() ? fs::path(std::u8string(pic.path.begin(), pic.path.end())).filename().string() : pic.label).c_str());
      if (!pic.label.empty()) {
        const ImVec2 ts = text_size(pic.label.c_str());
        const ImVec2 la(a.x + 8.0f, b.y - ts.y - 12.0f);
        dl->AddRectFilled(la, ImVec2(la.x + ts.x + 12.0f, la.y + ts.y + 6.0f), IM_COL32(0, 0, 0, 160), 6.0f);
        dl->AddText(ImVec2(la.x + 6.0f, la.y + 3.0f), hex(look::fg), pic.label.c_str());
      }
    };
    const float main_w = avail.x - (side_w > 0.0f ? side_w + gap : 0.0f);
    tile(pics[0], p, ImVec2(p.x + main_w, p.y + area_h), 0);
    if (side_w > 0.0f) {
      const size_t rest = pics.size() - 1;
      const float each = std::min(side_w * 0.75f, (area_h - gap * float(rest - 1)) / float(rest));
      for (size_t i = 1; i < pics.size(); ++i) {
        const float y = p.y + float(i - 1) * (each + gap);
        if (y + each > p.y + area_h + 0.5f)
          break; // more than fit: Properties lists them all
        tile(pics[i], ImVec2(p.x + main_w + gap, y), ImVec2(p.x + avail.x, y + each), i);
      }
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + area_h));
    ImGui::Dummy(ImVec2(avail.x, 0.0f));
  }

  ImGui::Dummy(ImVec2(0.0f, 10.0f));
  section_label(users.empty() ? "NOT USED IN ANY CLIP YET" : ("USED IN " + std::to_string(users.size()) + (users.size() == 1 ? " CLIP" : " CLIPS")).c_str());
  if (users.empty()) {
    ImGui::TextColored(hexv(look::fg3), "A generated clip uses it when its workflow has it, or its prompt names it as {%s}.", name.c_str());
  } else {
    if (soft_button("asset_show_all", "Show them in the timeline", ImVec2(0.0f, 26.0f))) {
      ws_ = Workspace::Edit;
      rail_tab_ = 9; // the Cast panel, with this entry picked: the timeline outlines its clips
      set_pick("cast", selected_entity_);
    }
    ImGui::BeginChild("##users", ImVec2(0.0f, 0.0f));
    for (const ClipUi *c : users) {
      ImGui::PushID(c->id.c_str());
      const std::string label = clock_of(double(c->start) / std::max(1.0, fps())) + "   " + (c->name.empty() ? c->id : c->name);
      if (ImGui::Selectable(label.c_str(), false, 0, ImVec2(0.0f, 24.0f))) {
        const std::string id = c->id;
        const int64_t start = c->start;
        pending_ = [this, id, start] { // to the Edit workspace, with the clip selected and the playhead on it
          ws_ = Workspace::Edit;
          select_clips({id}, false);
          seek(start);
        };
      }
      ui_mark("asset_clip:" + (c->name.empty() ? c->id : c->name));
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Open it in the Edit workspace");
      ImGui::PopID();
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

// ---- Properties: the selected entry's form, the same as the Inspector's in the Edit workspace ------------------------------------------

// The 3D viewport: every entry with a model, in the Outliner's order (characters, places, props; by name), standing in a
// lineup. A click selects (in the Outliner too), the handle scales the selected one (undoable, as every change is).
void App::draw_viewport() {
  ATM_PROFILE_SCOPE("ui.world_viewport");
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::stage_b));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::Begin("Viewport", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  solo_panel();
  ui_mark_tab("Viewport");
  viewport_focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  if (!scene_view_)
    scene_view_ = std::make_unique<SceneView>();

  const json &cast = object_in(doc_, "cast");
  const auto model_path = [&](const json &entry) {
    const std::string rel = atm::gen::cast_model(entry);
    const fs::path raw(std::u8string(rel.begin(), rel.end()));
    const fs::path abs = raw.is_absolute() ? raw : fs::path(std::u8string(project_path_.begin(), project_path_.end())) / raw;
    const std::u8string u8 = abs.u8string();
    return std::string(u8.begin(), u8.end());
  };
  const auto item_of = [&](const std::string &key, const json &entry) {
    const json &model = entry["model"];
    SceneItem item;
    item.id = key;
    item.name = entry.value("name", key);
    item.path = model_path(entry);
    item.scale = model.value("scale", 1.0f);
    item.up_z = model.value("up", std::string("y")) == "z";
    return item;
  };
  std::vector<SceneItem> items;
  int without = 0;
  const json &scene = object_in(object_in(doc_, "scenes"), world_scene_.c_str());
  const bool in_scene = !world_scene_.empty() && !scene.empty();
  if (in_scene) {
    // The set, around everything and not picked; then each placement where it stands.
    const std::string set = scene.value("set", json()).is_string() ? scene["set"].get<std::string>() : std::string();
    if (const json &entry = object_in(cast, set.c_str()); !set.empty() && !atm::gen::cast_model(entry).empty()) {
      SceneItem item = item_of("set:" + set, entry);
      item.placed = true;
      item.pickable = false;
      items.push_back(std::move(item));
    }
    for (auto p = object_in(scene, "placements").begin(); p != object_in(scene, "placements").end(); ++p) {
      const json &entry = object_in(cast, p->value("entry", std::string()).c_str());
      if (atm::gen::cast_model(entry).empty()) {
        ++without;
        continue;
      }
      SceneItem item = item_of(p.key(), entry);
      item.placed = true;
      const json pos = p->value("position", json::array({0.0, 0.0, 0.0}));
      for (int i = 0; i < 3; ++i)
        item.position[i] = pos.is_array() && pos.size() == 3 && pos[size_t(i)].is_number() ? pos[size_t(i)].get<float>() : 0.0f;
      item.turn = p->value("turn", 0.0f);
      items.push_back(std::move(item));
    }
  } else {
    for (int k = 0; k < 3; ++k) {
      std::vector<std::pair<std::string, const json *>> rows;
      for (auto it = cast.begin(); it != cast.end(); ++it)
        if (it->is_object() && kind_of(*it) == k)
          rows.emplace_back(it.key(), &*it);
      std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return lower(a.second->value("name", a.first)) < lower(b.second->value("name", b.first)); });
      for (const auto &[id, entry] : rows) {
        if (atm::gen::cast_model(*entry).empty()) {
          ++without;
          continue;
        }
        items.push_back(item_of(id, *entry));
      }
    }
  }
  const bool any_model = !items.empty();
  scene_view_->set_items(std::move(items));

  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  viewport_at_ = p0;
  viewport_size_ = avail;
  const std::string selected = in_scene ? selected_placement_ : selected_entity_;
  // The handle's tools, top right, in a scene (a lineup only scales: where its entries stand is not saved).
  const auto toolbar = [&] {
    if (!in_scene || !scene_view_->movable())
      return;
    const struct {
      const char *id, *label, *tip;
      Handle mode;
    } tools[] = {{"viewport_move", "Move  W", "Move the selected one (Ctrl snaps to 10 cm)", Handle::Move},
                 {"viewport_turn", "Turn  E", "Turn it around up (Ctrl snaps to 15 degrees)", Handle::Turn},
                 {"viewport_scale", "Scale  R", "Size its model: in every scene, as Properties' Scale", Handle::Scale}};
    float x = p0.x + avail.x - 12.0f;
    for (const auto &t : tools)
      x -= text_size(t.label).x + 24.0f + 6.0f;
    for (const auto &t : tools) {
      ImGui::SetCursorScreenPos(ImVec2(x, p0.y + 12.0f));
      const float w = text_size(t.label).x + 24.0f;
      if (soft_button(t.id, t.label, ImVec2(w, 28.0f), true, scene_view_->handle() == t.mode))
        scene_view_->set_handle(t.mode);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", t.tip);
      x += w + 6.0f;
    }
  };
  const SceneEvents ev = scene_view_->draw(renderer_, avail, selected, toolbar);
  ui_mark("viewport");
  // A cast entry dragged from the Outliner and let go of here stands where it was let go of, on the ground.
  if (in_scene && ImGui::BeginDragDropTargetCustom(ImRect(p0, ImVec2(p0.x + avail.x, p0.y + avail.y)), ImGui::GetID("##viewport_drop"))) {
    if (const ImGuiPayload *payload = ImGui::AcceptDragDropPayload("ATTOME_CAST")) {
      const std::string entry(static_cast<const char *>(payload->Data), size_t(payload->DataSize));
      float at[3] = {0.0f, 0.0f, 0.0f};
      const bool hit = scene_view_->ground_at(ImGui::GetMousePos(), at);
      pending_ = [this, entry, hit, x = at[0], z = at[2]] {
        const float where[3] = {x, 0.0f, z};
        world_place(entry, hit ? where : nullptr);
      };
    }
    ImGui::EndDragDropTarget();
  }
  // For tests: the middle of the scale handle (it scales the whole model), when it is inside the panel. Last in the
  // window, so the cursor is left where an item was.
  if (ImVec2 h; scene_view_->handle_at(h) && h.x > p0.x + 8.0f && h.y > p0.y + 8.0f && h.x < p0.x + avail.x - 8.0f && h.y < p0.y + avail.y - 8.0f) {
    ImGui::SetCursorScreenPos(ImVec2(h.x - 5.0f, h.y - 5.0f));
    ImGui::Dummy(ImVec2(10.0f, 10.0f));
    ui_mark("viewport_handle");
  }
  if (ImVec2 h; in_scene && scene_view_->handle_arrow_at(h) && h.x > p0.x + 8.0f && h.y > p0.y + 8.0f && h.x < p0.x + avail.x - 8.0f &&
                h.y < p0.y + avail.y - 8.0f) {
    ImGui::SetCursorScreenPos(ImVec2(h.x - 2.0f, h.y - 2.0f));
    ImGui::Dummy(ImVec2(4.0f, 4.0f));
    ui_mark("viewport_handle_arrow");
  }
  ImDrawList *dl = ImGui::GetWindowDrawList();

  // Words over the picture: what is selected and how tall it stands, what could not be shown, and how to move about.
  const auto note = [&](ImVec2 at, const std::string &text, uint32_t colour) {
    const ImVec2 ts = text_size(text.c_str());
    dl->AddRectFilled(ImVec2(at.x - 6.0f, at.y - 3.0f), ImVec2(at.x + ts.x + 6.0f, at.y + ts.y + 3.0f), IM_COL32(0, 0, 0, 150), 5.0f);
    dl->AddText(at, hex(colour), text.c_str());
    return ts.y + 10.0f;
  };
  float y = p0.y + 12.0f;
  if (!scene_view_->error().empty()) {
    y += note(ImVec2(p0.x + 14.0f, y), "3D cannot be drawn here: " + scene_view_->error(), look::blocked);
  } else if (!any_model) {
    const char *text = in_scene ? (without > 0 ? "What is placed here has no 3D model yet. Select it and choose a model (.glb) in Properties."
                                               : "Nothing is placed in this scene yet. Drag a character, place or prop from the Outliner and let go of it here.")
                       : cast.empty() ? "The cast is empty. Add a character, a place or a prop with + in the Outliner."
                                      : "No entry has a 3D model yet. Select one and choose a model (.glb) in Properties: it stands here, on the ground, beside the others.";
    const float wrap = std::min(avail.x - 40.0f, 460.0f);
    const ImVec2 ts = ImGui::CalcTextSize(text, nullptr, false, wrap);
    dl->AddText(nullptr, 0.0f, ImVec2(p0.x + (avail.x - ts.x) * 0.5f, p0.y + (avail.y - ts.y) * 0.45f), hex(look::fg3), text, nullptr, wrap);
  }
  if (!selected_entity_.empty() && cast.contains(selected_entity_)) {
    const std::string name = cast[selected_entity_].value("name", selected_entity_);
    const float tall = scene_view_->height_of(selected);
    char line[160];
    if (tall > 0.0f)
      std::snprintf(line, sizeof line, "%s   %.2f m tall", name.c_str(), tall);
    else
      std::snprintf(line, sizeof line, "%s has no 3D model", name.c_str());
    y += note(ImVec2(p0.x + 14.0f, y), line, tall > 0.0f ? look::fg : look::fg3);
  }
  for (const auto &[id, why] : scene_view_->problems()) {
    std::string entry = id.rfind("set:", 0) == 0 ? id.substr(4) : id;
    if (in_scene && id.rfind("plc_", 0) == 0)
      entry = object_in(object_in(scene, "placements"), id.c_str()).value("entry", id);
    const std::string name = cast.contains(entry) ? cast[entry].value("name", entry) : entry;
    y += note(ImVec2(p0.x + 14.0f, y), name + ": " + why, look::blocked);
  }
  if (any_model) {
    std::string help = in_scene ? "W move   E turn   R scale   Ctrl: snap   Drag: orbit   Right-drag: pan   Wheel: nearer   F / Home: frame"
                                : "Drag: turn   Right-drag: move   Wheel: nearer   F: frame selected   Home: frame all";
    if (without > 0)
      help += "   (" + std::to_string(without) + (without == 1 ? " entry has" : " entries have") + " no model)";
    note(ImVec2(p0.x + 14.0f, p0.y + avail.y - text_size(help.c_str()).y - 12.0f), help, look::fg3);
  }

  if (ev.clicked) {
    if (ev.picked.empty()) {
      if (!selected_entity_.empty()) { // a click on the ground selects nothing, as Esc does (a new entry being written stays)
        cast_editing_ = false;
        selected_entity_.clear();
        selected_placement_.clear();
        clear_pick();
      }
    } else if (in_scene) {
      world_select(object_in(object_in(scene, "placements"), ev.picked.c_str()).value("entry", std::string()));
      selected_placement_ = ev.picked;
    } else {
      world_select(ev.picked);
    }
  }
  if (!ev.scaled.empty() && ev.scaled == selected)
    cast_set_model({{"scale", std::round(double(ev.new_scale) * 1000.0) / 1000.0}});
  if (!ev.moved.empty() && in_scene && ev.moved == selected_placement_) {
    const auto r = [](float v, double step) { return std::round(double(v) / step) * step; };
    float turn = ev.new_turn;
    while (turn > 180.0f)
      turn -= 360.0f;
    while (turn <= -180.0f)
      turn += 360.0f;
    world_scene_update({{"move", json::array({{{"placement", ev.moved},
                                               {"position", {r(ev.new_position[0], 0.001), r(ev.new_position[1], 0.001), r(ev.new_position[2], 0.001)}},
                                               {"turn", r(turn, 0.1)}}})}},
                       "move");
  }
  ImGui::End();
}

void App::draw_world_properties() {
  ATM_PROFILE_SCOPE("ui.world_properties");
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::panel));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
  ImGui::Begin("Properties", nullptr, ImGuiWindowFlags_NoTitleBar);
  solo_panel();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  if (!world_scene_.empty() && !selected_placement_.empty())
    draw_placement_form();
  if (cast_editing_) {
    draw_cast_inspector();
  } else if (!world_scene_.empty()) {
    draw_scene_form();
  } else {
    ImGui::PushFont(g_fonts.bold, 15.0f);
    ImGui::TextUnformatted("Properties");
    ImGui::PopFont();
    panel_hint("The name, look, pictures, voice and attributes of what is selected in the Outliner.");
  }
  ImGui::End();
}

} // namespace atm::editor
