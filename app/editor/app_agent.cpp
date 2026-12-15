// The Agent panel (docs/plans/world-and-3d-workspace.md, Step 6): ask for an edit in words, in any workspace. The engine runs the agent
// program (agent.send, a job) with Attome's Tools; this panel shows the conversation (agent.read), what is selected goes with each
// message as lines the user can take off, and one Undo takes back the agent's whole turn (project.undo whole_task).
#include "app_support.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

#include <imgui.h>
#include <imgui_internal.h>

namespace atm::editor {
namespace {

std::string name_of(const json &owner, const std::string &id) {
  const json &o = object_in(owner, id.c_str());
  const std::string name = o.value("name", std::string());
  return name.empty() ? id : name;
}

// The name of a Stable ID in the project (a cast entry, a scene, a shot, a placement by its entry), or "" when it names none.
std::string name_in_doc(const json &doc, const std::string &id) {
  const json &cast = object_in(doc, "cast");
  if (cast.contains(id))
    return name_of(cast, id);
  const json &scenes = object_in(doc, "scenes");
  if (scenes.contains(id))
    return name_of(scenes, id);
  for (auto it = scenes.begin(); it != scenes.end(); ++it) {
    if (!it->is_object())
      continue;
    const json &shots = object_in(*it, "shots");
    if (shots.contains(id))
      return name_of(shots, id);
    const json &placements = object_in(*it, "placements");
    if (placements.contains(id))
      return name_of(cast, object_in(placements, id.c_str()).value("entry", std::string()));
  }
  return {};
}

// The agent writes Markdown; the panel shows it as plain text: "**Mio:**" -> "Mio:".
std::string plain(std::string text) {
  for (size_t at; (at = text.find("**")) != std::string::npos;)
    text.erase(at, 2);
  return text;
}

// A Tool call in one line: its first few plain parameters ("name: Mio, pose: sitting"), never the project path; IDs by their names.
std::string tool_summary(const json &input, const json &doc) {
  std::string out;
  int shown = 0;
  if (!input.is_object())
    return out;
  for (auto it = input.begin(); it != input.end() && shown < 3; ++it) {
    if (it.key() == "project" || it.key() == "task_id")
      continue;
    std::string value;
    if (it->is_string()) {
      value = it->get<std::string>();
      if (const std::string name = name_in_doc(doc, value); !name.empty())
        value = name;
    }
    else if (it->is_number() || it->is_boolean())
      value = it->dump();
    else
      continue;
    if (value.size() > 40)
      value = value.substr(0, 37) + "...";
    out += (out.empty() ? "" : ", ") + it.key() + ": " + value;
    ++shown;
  }
  return out;
}

// A context line as the panel shows it: without the IDs in brackets ("Selected shot: Wide (sht_01...) in the scene Pier (scn_01...)" ->
// "Selected shot: Wide in the scene Pier"). The agent gets them with the IDs.
std::string without_ids(const std::string &line) {
  std::string out;
  for (size_t i = 0; i < line.size();) {
    if (line.compare(i, 2, " (") == 0) {
      const size_t close = line.find(')', i);
      const size_t us = line.find('_', i + 2);
      if (close != std::string::npos && us != std::string::npos && us < close && us - (i + 2) >= 2 && us - (i + 2) <= 4 &&
          line.find(' ', i + 2) > close) {
        i = close + 1;
        continue;
      }
    }
    out += line[i++];
  }
  return out;
}

std::string clipped(const std::string &text, size_t most) { return text.size() <= most ? text : text.substr(0, most) + "\n..."; }

} // namespace

std::vector<std::string> App::agent_context() const {
  std::vector<std::string> out;
  const char *ws = ws_ == Workspace::World ? "World" : ws_ == Workspace::Shot ? "Shot" : ws_ == Workspace::Generate ? "Workflows" : "Edit";
  out.push_back(std::string("Workspace: ") + ws);
  const json &cast = object_in(doc_, "cast");
  const json &scenes = object_in(doc_, "scenes");
  if (ws_ == Workspace::World) {
    if (!world_scene_.empty()) {
      const json &scene = object_in(scenes, world_scene_.c_str());
      out.push_back("Open scene: " + name_of(scenes, world_scene_) + " (" + world_scene_ + ")");
      if (!selected_placement_.empty()) {
        const std::string entry = object_in(object_in(scene, "placements"), selected_placement_.c_str()).value("entry", std::string());
        out.push_back("Selected placement: " + name_of(cast, entry) + " in this scene (" + selected_placement_ + ")");
      }
    }
    if (cast_editing_ && !selected_entity_.empty())
      out.push_back("Selected cast entry: " + name_of(cast, selected_entity_) + " (" + selected_entity_ + ")");
  } else if (ws_ == Workspace::Shot) {
    if (!selected_shot_.empty()) {
      const json &scene = object_in(scenes, shot_scene_.c_str());
      out.push_back("Selected shot: " + name_of(object_in(scene, "shots"), selected_shot_) + " (" + selected_shot_ + ") in the scene " +
                    name_of(scenes, shot_scene_) + " (" + shot_scene_ + ")");
    }
  } else if (ws_ == Workspace::Edit) {
    if (!selected_clip_.empty())
      for (const TrackUi &t : tracks_)
        for (const ClipUi &c : t.clips)
          if (c.id == selected_clip_)
            out.push_back("Selected clip: " + (c.name.empty() ? file_name(c.path) : c.name) + " (" + c.id + ") on the track " + t.id);
    out.push_back("Playhead: " + timecode(playhead_));
  }
  return out;
}

void App::agent_open_conversation(const std::string &id) {
  agent_.conversation = id;
  agent_.fresh = id.empty();
  agent_.events = json::array();
  agent_.count = 0;
  agent_.running = false;
  agent_.open_tools.clear();
  agent_.next_poll = 0.0;
  agent_.to_end = true;
}

void App::agent_poll() {
  if (agent_.project != project_path_) { // another project: its own conversations
    agent_open_conversation("");
    agent_.fresh = false;
    agent_.project = project_path_;
    agent_.conversations = json::array();
    agent_.checked = false;
  }
  if (project_path_.empty())
    return;
  RpcError error;
  if (!agent_.checked) {
    json status;
    if (client_.call("agent.status", json::object(), status, error)) {
      agent_.ready = status.value("ready", false);
      agent_.hint = status.value("hint", std::string());
    }
    agent_.checked = true;
  }
  if (clock_ < agent_.next_poll)
    return;
  agent_.next_poll = clock_ + (agent_.running ? 0.25 : 2.0);
  json params = {{"project", project_path_}, {"after", agent_.fresh ? 0 : agent_.count}};
  if (!agent_.conversation.empty())
    params["conversation"] = agent_.conversation;
  json r;
  if (!client_.call("agent.read", params, r, error))
    return;
  agent_.conversations = r.value("conversations", json::array());
  if (agent_.fresh)
    return; // a new conversation starts with the next message
  const std::string read = r.value("conversation", std::string());
  if (agent_.conversation.empty())
    agent_.conversation = read;
  else if (read != agent_.conversation)
    return;
  for (const json &e : r.value("events", json::array())) {
    agent_.events.push_back(e);
    agent_.to_end = true;
  }
  agent_.count += r.value("events", json::array()).size();
  const bool was = agent_.running;
  agent_.running = r.value("running", false);
  agent_.job = r.value("job_id", std::string());
  agent_.detail = r.value("detail", std::string());
  if (was && !agent_.running)
    refresh(); // the turn's edits and their names in the History
}

void App::agent_send() {
  std::string text = agent_.input;
  const size_t a = text.find_first_not_of(" \t\r\n"), b = text.find_last_not_of(" \t\r\n");
  if (a == std::string::npos || agent_.running || !agent_.ready)
    return;
  text = text.substr(a, b - a + 1);
  json context = json::array();
  for (const std::string &line : agent_context())
    if (!agent_.removed.count(line))
      context.push_back(line);
  json params = {{"project", project_path_}, {"message", text}, {"context", context}};
  if (agent_.fresh)
    params["new"] = true;
  else if (!agent_.conversation.empty())
    params["conversation"] = agent_.conversation;
  json r;
  if (!rpc("agent.send", params, r))
    return;
  const std::string conversation = r.value("conversation", std::string());
  if (conversation != agent_.conversation)
    agent_open_conversation(conversation);
  agent_.fresh = false;
  agent_.running = true;
  agent_.job = r.value("job_id", std::string());
  agent_.detail = "The agent is answering";
  agent_.input[0] = '\0';
  agent_.next_poll = 0.0;
  agent_.to_end = true;
  agent_.focus_input = true;
}

void App::draw_agent(const char *window, const char *beside) {
  if (!show_agent_ || project_path_.empty())
    return;
  ATM_PROFILE_SCOPE("ui.agent");
  agent_poll();
  // The first time in a workspace, and with no place saved for it: under that workspace's panel on the right.
  if (!agent_.docked.count(window)) {
    agent_.docked.insert(window);
    ImGuiWindow *b = ImGui::FindWindowByName(beside);
    if (!ImGui::FindWindowSettingsByID(ImHashStr(window)) && b && b->DockNode) {
      ImGuiDockNode *node = b->DockNode;
      const ImGuiID root = ImGui::DockNodeGetRootNode(node)->ID;
      ImGuiID up = 0, down = 0;
      ImGui::DockBuilderSplitNode(node->ID, ImGuiDir_Down, 0.52f, &down, &up);
      ImGui::DockBuilderDockWindow(window, down);
      ImGui::DockBuilderFinish(root);
    }
  }
  ImGui::PushStyleColor(ImGuiCol_WindowBg, hexv(look::panel));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
  ImGui::SetNextWindowSize(ImVec2(380.0f * s_, 560.0f * s_), ImGuiCond_FirstUseEver);
  const bool visible = ImGui::Begin(window, &show_agent_, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  solo_panel();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  if (!visible) {
    ImGui::End();
    return;
  }

  // The header: the name, the conversations, close.
  ImGui::PushFont(g_fonts.bold, 15.0f);
  ImGui::TextUnformatted("Agent");
  ImGui::PopFont();
  ui_mark("agent:title");
  const float close_w = 26.0f * s_, list_w = text_size("Conversations").x + 24.0f;
  ImGui::SameLine(std::max(0.0f, ImGui::GetContentRegionMax().x - close_w - list_w - 6.0f));
  if (soft_button("agent_conversations", "Conversations", ImVec2(list_w, 24.0f * s_)))
    ImGui::OpenPopup("##agent_conversations");
  ImGui::SameLine();
  if (soft_button("agent_close", "x", ImVec2(close_w, 24.0f * s_)))
    show_agent_ = false;
  if (ImGui::BeginPopup("##agent_conversations")) {
    if (menu_item("New conversation", nullptr, agent_.fresh)) {
      agent_open_conversation("");
      agent_.focus_input = true;
    }
    ui_mark("button:agent_new");
    if (!agent_.conversations.empty())
      ImGui::Separator();
    for (const json &c : agent_.conversations) {
      const std::string id = c.value("id", std::string());
      std::string title = c.value("title", std::string());
      if (title.empty())
        title = id;
      ImGui::PushID(id.c_str());
      if (menu_item(title, nullptr, !agent_.fresh && id == agent_.conversation) && id != agent_.conversation)
        agent_open_conversation(id);
      ui_mark("agent_conversation:" + title);
      ImGui::PopID();
    }
    ImGui::EndPopup();
  }

  if (!agent_.ready) {
    panel_hint("The agent is a program on this computer that reads what you ask and makes the edits with the same Tools as the editor. "
               "It was not found.");
    if (!agent_.hint.empty())
      panel_hint(agent_.hint.c_str());
    if (soft_button("agent_check", "Look again", ImVec2(0.0f, 28.0f * s_)))
      agent_.checked = false;
    ImGui::End();
    return;
  }

  // What goes with the message: the workspace and the selection, each with an x to leave it out.
  const std::vector<std::string> context = agent_context();
  std::erase_if(agent_.removed, [&](const std::string &line) { return std::find(context.begin(), context.end(), line) == context.end(); });
  const float width = ImGui::GetContentRegionAvail().x;
  const float chip_h = 22.0f * s_, gap = 6.0f;
  int rows = 0;
  {
    float x = width;
    for (const std::string &line : context)
      if (!agent_.removed.count(line)) {
        const float w = std::min(width, text_size(without_ids(line).c_str()).x * 0.86f + 34.0f * s_);
        if (x + w > width) {
          ++rows;
          x = 0.0f;
        }
        x += w + gap;
      }
  }
  const float input_h = 66.0f * s_, buttons_h = 30.0f * s_;
  const float bottom_h = rows * (chip_h + gap) + input_h + buttons_h + 3.0f * ImGui::GetStyle().ItemSpacing.y + 6.0f;

  // The conversation.
  ImGui::BeginChild("##agent_log", ImVec2(0.0f, -bottom_h), ImGuiChildFlags_None, ImGuiWindowFlags_None);
  if (agent_.events.empty() || agent_.fresh) {
    panel_hint("Ask for an edit in words, for example: \"put her on the bench, sitting, and make this shot a close-up from her left\". "
               "The agent works with the same Tools as the editor and you see each edit as it is made. What is selected goes with the "
               "message (the lines under this). One Undo takes back everything the agent did in a turn.");
  }
  std::map<std::string, const json *> results;
  std::map<int, std::string> task_of_turn;
  for (const json &e : agent_.events) {
    if (e.value("kind", "") == "result")
      results[e.value("id", std::string())] = &e;
    if (e.value("kind", "") == "user")
      task_of_turn[e.value("turn", 0)] = e.value("task", std::string());
  }
  std::string head_task;
  if (history_.contains("changesets") && history_.contains("head") && history_["head"].is_string())
    for (const json &cs : history_["changesets"])
      if (cs.value("id", "") == history_["head"].get<std::string>())
        head_task = cs.value("task", std::string());
  int last_turn = 0;
  for (const json &e : agent_.events)
    last_turn = std::max(last_turn, e.value("turn", 0));
  const float wrap = ImGui::GetContentRegionAvail().x;
  ImDrawList *dl = ImGui::GetWindowDrawList();
  for (size_t i = 0; i < agent_.events.size() && !agent_.fresh; ++i) {
    const json &e = agent_.events[i];
    const std::string kind = e.value("kind", "");
    ImGui::PushID(int(i));
    if (kind == "user") {
      // The message in a box, and the lines that went with it under it, small.
      ImGui::Dummy(ImVec2(0.0f, 4.0f));
      dl->ChannelsSplit(2);
      dl->ChannelsSetCurrent(1);
      const ImVec2 p = ImGui::GetCursorScreenPos();
      ImGui::Indent(8.0f);
      ImGui::Dummy(ImVec2(0.0f, 2.0f));
      ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrap - 24.0f);
      ImGui::TextColored(hexv(look::fg), "%s", e.value("text", "").c_str());
      for (const json &line : e.value("context", json::array()))
        if (line.is_string()) {
          ImGui::PushFont(g_fonts.ui, 11.5f);
          ImGui::TextColored(hexv(look::fg3), "%s", without_ids(line.get<std::string>()).c_str());
          ImGui::PopFont();
        }
      ImGui::PopTextWrapPos();
      ImGui::Dummy(ImVec2(0.0f, 2.0f));
      ImGui::Unindent(8.0f);
      const ImVec2 q(p.x + wrap, ImGui::GetItemRectMax().y + 4.0f);
      dl->ChannelsSetCurrent(0);
      dl->AddRectFilled(p, q, hex(look::raised), 8.0f);
      dl->ChannelsMerge();
      ImGui::Dummy(ImVec2(0.0f, 6.0f));
    } else if (kind == "text") {
      ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrap);
      ImGui::TextColored(hexv(look::fg), "%s", plain(e.value("text", "")).c_str());
      ImGui::PopTextWrapPos();
      ImGui::Dummy(ImVec2(0.0f, 2.0f));
    } else if (kind == "tool") {
      // One line: the Tool, a few parameters, and how it ended; a click shows the parameters and the answer.
      const std::string id = e.value("id", std::string());
      const auto r = results.find(id);
      const bool done = r != results.end(), good = done && r->second->value("ok", true);
      const bool open = agent_.open_tools.count(id) > 0;
      const float line_h = ImGui::GetTextLineHeight() + 6.0f;
      const ImVec2 p = ImGui::GetCursorScreenPos();
      if (ImGui::InvisibleButton("##tool", ImVec2(wrap, line_h))) {
        if (open)
          agent_.open_tools.erase(id);
        else
          agent_.open_tools.insert(id);
      }
      ui_mark("agent_tool:" + e.value("name", std::string()));
      if (ImGui::IsItemHovered())
        dl->AddRectFilled(p, ImVec2(p.x + wrap, p.y + line_h), hex(look::panel2), 6.0f);
      const uint32_t dot = !done ? (agent_.running && e.value("turn", 0) == last_turn ? look::accent2 : look::fg3) : good ? look::ok : look::blocked;
      dl->AddCircleFilled(ImVec2(p.x + 8.0f, p.y + line_h * 0.5f), 3.5f, hex(dot));
      const std::string name = e.value("name", std::string());
      const std::string summary = tool_summary(e.value("input", json::object()), doc_);
      ImGui::PushFont(g_fonts.mono, 12.0f);
      const float tx = p.x + 18.0f, ty = p.y + (line_h - ImGui::GetTextLineHeight()) * 0.5f;
      dl->AddText(ImVec2(tx, ty), hex(look::fg2), (std::string(open ? "v " : "> ") + name).c_str());
      const float nx = tx + text_size((std::string("> ") + name).c_str()).x + 8.0f;
      ImGui::PopFont();
      if (!summary.empty() && nx < p.x + wrap - 20.0f)
        dl->AddText(ImVec2(nx, ty), hex(look::fg3), ellipsize(summary, p.x + wrap - nx - 4.0f).c_str());
      if (open) {
        ImGui::Indent(18.0f);
        ImGui::PushFont(g_fonts.mono, 11.5f);
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrap - 24.0f);
        ImGui::TextColored(hexv(look::fg3), "parameters");
        ImGui::TextColored(hexv(look::fg2), "%s", clipped(e.value("input", json::object()).dump(1), 1500).c_str());
        if (done) {
          ImGui::TextColored(hexv(good ? look::fg3 : look::blocked), good ? "answer" : "refused");
          ImGui::TextColored(hexv(look::fg2), "%s", clipped(r->second->value("text", std::string()), 1500).c_str());
          if (r->second->value("images", 0) > 0)
            ImGui::TextColored(hexv(look::fg3), "(%d picture%s the agent looked at)", r->second->value("images", 0), r->second->value("images", 0) == 1 ? "" : "s");
        }
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::Unindent(18.0f);
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
      }
    } else if (kind == "done") {
      ImGui::PushFont(g_fonts.ui, 12.0f);
      if (e.value("stopped", false)) {
        ImGui::TextColored(hexv(look::fg3), "Stopped.");
      } else if (!e.value("ok", false)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + wrap);
        ImGui::TextColored(kError, "%s", e.value("text", std::string("The agent did not answer.")).c_str());
        ImGui::PopTextWrapPos();
      }
      // The last turn, while its edits are the newest in the History: take them all back.
      const std::string task = task_of_turn.count(e.value("turn", 0)) ? task_of_turn[e.value("turn", 0)] : std::string();
      if (e.value("turn", 0) == last_turn && !task.empty() && task == head_task && !agent_.running) {
        if (soft_button("agent_undo", "Undo this turn", ImVec2(0.0f, 24.0f * s_)))
          pending_ = [this] { history_step(true); };
      }
      ImGui::PopFont();
      ImGui::Dummy(ImVec2(0.0f, 2.0f));
      ImGui::Separator();
    }
    ImGui::PopID();
  }
  if (agent_.running && !agent_.fresh) {
    const int dots = int(std::fmod(clock_ * 3.0, 4.0));
    ImGui::TextColored(hexv(look::accent2), "%s%s", (agent_.detail.empty() ? std::string("Working") : agent_.detail).c_str(), std::string(size_t(dots), '.').c_str());
    ui_mark("agent:working");
  }
  if (agent_.to_end) {
    ImGui::SetScrollHereY(1.0f);
    agent_.to_end = false;
  }
  ImGui::EndChild();

  // The context lines, as chips, in rows.
  {
    const ImVec2 start = ImGui::GetCursorScreenPos();
    float x = 0.0f, y = 0.0f;
    bool any = false;
    for (const std::string &line : context) {
      if (agent_.removed.count(line))
        continue;
      const std::string shown = without_ids(line);
      const float w = std::min(width, text_size(shown.c_str()).x * 0.86f + 34.0f * s_);
      if (any && x + w > width) {
        x = 0.0f;
        y += chip_h + gap;
      }
      any = true;
      const ImVec2 p(start.x + x, start.y + y);
      x += w + gap;
      ImGui::PushID(line.c_str());
      ImDrawList *cl = ImGui::GetWindowDrawList();
      cl->AddRectFilled(p, ImVec2(p.x + w, p.y + chip_h), hex(look::panel2), chip_h * 0.5f);
      cl->AddRect(p, ImVec2(p.x + w, p.y + chip_h), hex(look::line2), chip_h * 0.5f);
      ImGui::PushFont(g_fonts.ui, 11.5f);
      cl->PushClipRect(p, ImVec2(p.x + w - 22.0f * s_, p.y + chip_h), true);
      cl->AddText(ImVec2(p.x + 9.0f, p.y + (chip_h - ImGui::GetTextLineHeight()) * 0.5f), hex(look::fg2), shown.c_str());
      cl->PopClipRect();
      ImGui::PopFont();
      ImGui::SetCursorScreenPos(ImVec2(p.x + w - 20.0f * s_, p.y));
      if (ImGui::InvisibleButton("##x", ImVec2(18.0f * s_, chip_h)))
        agent_.removed.insert(line);
      std::string slug = line.substr(0, line.find(':')); // "Selected cast entry" -> "selected_cast_entry", for the tests
      for (char &ch : slug)
        ch = ch == ' ' ? '_' : char(std::tolower(static_cast<unsigned char>(ch)));
      ui_mark("agent_chip:" + slug);
      const bool hot = ImGui::IsItemHovered();
      const ImVec2 c(p.x + w - 11.0f * s_, p.y + chip_h * 0.5f);
      const float k = 3.5f * s_;
      cl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), hex(hot ? look::fg : look::fg3), 1.5f);
      cl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), hex(hot ? look::fg : look::fg3), 1.5f);
      if (hot)
        ImGui::SetTooltip("Leave this out of the message:\n%s", line.c_str());
      ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(start);
    if (any)
      ImGui::Dummy(ImVec2(width, y + chip_h));
  }

  // The message, and Send or Stop.
  if (agent_.focus_input) {
    ImGui::SetKeyboardFocusHere();
    agent_.focus_input = false;
  }
  const ImVec2 box = ImGui::GetCursorScreenPos();
  const bool entered = ImGui::InputTextMultiline("##agent_input", agent_.input, sizeof agent_.input, ImVec2(-1.0f, input_h),
                                                 ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine);
  ui_mark("field:agent_input");
  if (agent_.input[0] == '\0' && !ImGui::IsItemActive())
    ImGui::GetWindowDrawList()->AddText(ImVec2(box.x + 8.0f, box.y + 6.0f), hex(look::fg3), "Ask the agent...");
  if (entered) {
    agent_send();
    agent_.focus_input = true;
  }
  if (agent_.running) {
    if (soft_button("agent_stop", "Stop", ImVec2(90.0f * s_, buttons_h - 4.0f)) && !agent_.job.empty()) {
      json unused;
      rpc("jobs.cancel", {{"job_id", agent_.job}}, unused);
      agent_.next_poll = 0.0;
    }
  } else {
    const bool any = std::string(agent_.input).find_first_not_of(" \t\r\n") != std::string::npos;
    if (soft_button("agent_send", "Send", ImVec2(90.0f * s_, buttons_h - 4.0f), any, true))
      agent_send();
  }
  ImGui::SameLine();
  ImGui::PushFont(g_fonts.ui, 11.5f);
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5.0f);
  ImGui::TextColored(hexv(look::fg3), "Enter sends, Ctrl+Enter a new line");
  ImGui::PopFont();
  ImGui::End();
}

} // namespace atm::editor
