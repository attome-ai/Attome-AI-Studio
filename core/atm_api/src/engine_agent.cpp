// The editor's Agent panel (docs/plans/world-and-3d-workspace.md, Step 6): agent.status, agent.send and agent.read. A turn starts the
// user's agent program (Claude Code, or the program in ATTOME_AGENT) as a child process with Attome's MCP server as its only tools, and
// reads its answer as a stream of JSON lines. Every edit of the turn carries the turn's task (ATTOME_TASK, which `attome mcp` and
// `attome call` add to each call as task_id), so project.undo {whole_task: true} takes the turn back in one step.
// The conversation is kept in the project folder, one event per line: .attome/agent/<conversation>.jsonl.
#include "engine_impl.hpp"

#include <fstream>
#include <random>
#include <sstream>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace atm::api {
namespace {

constexpr const char *kMcpPrefix = "mcp__attome__";

// Tools the agent may not call from the panel: they download programs or models (gigabytes). The agent says what and how big; the user
// starts them in the editor (Get ComfyUI, Get Blender, the Models panel).
constexpr const char *kNotForTheAgent[] = {"models_fetch", "comfyui_install", "blender_install", "ytdlp_install",
                                           "agent_send"};

constexpr const char *kAgentPrompt =
    "You are the agent inside the Attome editor (Attome AI Studio). The user is looking at the editor while you work: every edit you "
    "make with the Attome Tools appears there at once, and one Undo takes back everything you did in this turn.\n"
    "The project is: {project}\n"
    "Pass that path as \"project\" to the Tools. Each message may start with a [Context] block: the workspace the user is in and what "
    "is selected there; \"this\", \"her\", \"the shot\" usually mean the selection.\n"
    "Use only the Attome Tools. For a kind of video you have not made before read skill_list and the skill first. To see a shot as "
    "it is, use shot_render or see_frames. Long work (generation, render) returns a job: say that it is running; the editor shows it.\n"
    "Do not download anything: models_fetch, comfyui_install and blender_install are not given to you here. When something is "
    "missing, name it with its size and tell the user to get it in the editor.\n"
    "Answer briefly in plain words: what you did, or what you need to know.";

std::string read_all(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::vector<json> read_events(const fs::path &file) {
  std::vector<json> out;
  std::istringstream lines(read_all(file));
  for (std::string line; std::getline(lines, line);) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    json e = json::parse(line, nullptr, false);
    if (e.is_object()) // the last line may still be being written: it is read next time
      out.push_back(std::move(e));
  }
  return out;
}

bool append_event(const fs::path &file, const json &event) {
  std::ofstream out(file, std::ios::binary | std::ios::app);
  out << event.dump(-1, ' ', false, json::error_handler_t::replace) << '\n';
  return bool(out);
}

std::string new_uuid() {
  std::random_device rd;
  std::mt19937_64 gen((uint64_t(rd()) << 32) ^ rd() ^ uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()));
  uint64_t hi = gen(), lo = gen();
  hi = (hi & 0xFFFFFFFFFFFF0FFFull) | 0x4000ull;          // version 4
  lo = (lo & 0x3FFFFFFFFFFFFFFFull) | 0x8000000000000000ull; // variant 1
  char text[37];
  std::snprintf(text, sizeof text, "%08x-%04x-%04x-%04x-%012llx", unsigned(hi >> 32), unsigned((hi >> 16) & 0xFFFF), unsigned(hi & 0xFFFF),
                unsigned(lo >> 48), static_cast<unsigned long long>(lo & 0xFFFFFFFFFFFFull));
  return text;
}

fs::path agent_dir(const Project &pr) { return pr.dir / ".attome" / "agent"; }

// A conversation's ID is its file's name: letters, digits, '_' and '-' only, so it cannot name a file elsewhere.
bool good_conversation_id(const std::string &id) {
  if (id.empty() || id.size() > 64)
    return false;
  for (const char ch : id)
    if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_' && ch != '-')
      return false;
  return true;
}

// The project's conversations, the latest first.
std::vector<std::pair<std::string, fs::file_time_type>> conversations_of(const Project &pr) {
  std::vector<std::pair<std::string, fs::file_time_type>> out;
  std::error_code ec;
  for (const auto &entry : fs::directory_iterator(agent_dir(pr), ec))
    if (entry.path().extension() == ".jsonl")
      out.emplace_back(to_utf8(entry.path().stem()), entry.last_write_time(ec));
  std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.second != b.second ? a.second > b.second : a.first > b.first; });
  return out;
}

std::string short_text(const std::string &text, size_t most) {
  if (text.size() <= most)
    return text;
  size_t cut = most;
  while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) // not inside a UTF-8 character
    --cut;
  return text.substr(0, cut) + "...";
}

// "mcp__attome__scene_update" -> "scene.update": the MCP server writes a Tool's first '.' as '_' (Tool groups have no '_').
std::string tool_name(std::string name) {
  if (name.rfind(kMcpPrefix, 0) == 0)
    name = name.substr(std::strlen(kMcpPrefix));
  if (const size_t us = name.find('_'); us != std::string::npos)
    name[us] = '.';
  return name;
}

// One line of the agent program's stream (Claude Code's stream-json) as the panel's events.
std::vector<json> events_of(const std::string &line, int turn) {
  std::vector<json> out;
  const json m = json::parse(line, nullptr, false);
  const auto add = [&](json e) {
    e["turn"] = turn;
    out.push_back(std::move(e));
  };
  if (!m.is_object()) {
    add({{"kind", "log"}, {"text", short_text(line, 2000)}});
    return out;
  }
  const std::string type = m.value("type", "");
  if (type == "system" && m.value("subtype", "") == "init") {
    add({{"kind", "session"}, {"session", m.value("session_id", "")}});
  } else if (type == "assistant" || type == "user") {
    const json content = m.contains("message") && m["message"].is_object() ? m["message"].value("content", json()) : json();
    if (!content.is_array())
      return out;
    for (const json &c : content) {
      const std::string kind = c.value("type", "");
      if (type == "assistant" && kind == "text" && !c.value("text", "").empty()) {
        add({{"kind", "text"}, {"text", c.value("text", "")}});
      } else if (type == "assistant" && kind == "tool_use") {
        add({{"kind", "tool"}, {"id", c.value("id", "")}, {"name", tool_name(c.value("name", ""))}, {"input", c.value("input", json::object())}});
      } else if (type == "user" && kind == "tool_result") {
        std::string text;
        int images = 0;
        const json &body = c.contains("content") ? c["content"] : json();
        if (body.is_string()) {
          text = body.get<std::string>();
        } else if (body.is_array()) {
          for (const json &part : body) {
            if (part.value("type", "") == "text")
              text += (text.empty() ? "" : "\n") + part.value("text", "");
            else if (part.value("type", "") == "image")
              ++images;
          }
        }
        json e = {{"kind", "result"}, {"id", c.value("tool_use_id", "")}, {"ok", !c.value("is_error", false)}, {"text", short_text(text, 4000)}};
        if (images > 0)
          e["images"] = images;
        add(std::move(e));
      }
    }
  } else if (type == "result") {
    json e = {{"kind", "done"}, {"ok", !m.value("is_error", false) && m.value("subtype", "") == "success"}};
    if (m.contains("result") && m["result"].is_string())
      e["text"] = m["result"];
    if (m.contains("total_cost_usd"))
      e["cost_usd"] = m["total_cost_usd"];
    if (m.contains("num_turns"))
      e["steps"] = m["num_turns"];
    if (m.contains("session_id"))
      e["session"] = m["session_id"];
    add(std::move(e));
  }
  return out;
}

#if defined(_WIN32)
std::wstring widen(const std::string &utf8) {
  if (utf8.empty())
    return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0);
  std::wstring out(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), out.data(), n);
  return out;
}

// One argument as CommandLineToArgvW reads it back (backslashes before a quote are doubled).
std::wstring quote_arg(const std::wstring &arg) {
  std::wstring out = L"\"";
  size_t slashes = 0;
  for (const wchar_t ch : arg) {
    if (ch == L'\\') {
      ++slashes;
      continue;
    }
    if (ch == L'"') {
      out.append(slashes * 2 + 1, L'\\');
      out += L'"';
    } else {
      out.append(slashes, L'\\');
      out += ch;
    }
    slashes = 0;
  }
  out.append(slashes * 2, L'\\');
  return out + L"\"";
}

// The environment of this process with name=value added (or replaced), as CreateProcessW wants it.
std::wstring environment_with(const std::wstring &name, const std::wstring &value) {
  std::wstring block;
  if (wchar_t *env = GetEnvironmentStringsW()) {
    const std::wstring prefix = name + L"=";
    for (const wchar_t *p = env; *p; p += wcslen(p) + 1)
      if (_wcsnicmp(p, prefix.c_str(), prefix.size()) != 0) {
        block += p;
        block += L'\0';
      }
    FreeEnvironmentStringsW(env);
  }
  block += name + L"=" + value;
  block += L'\0';
  block += L'\0';
  return block;
}

// Runs the agent program without a window, stdin empty, both output streams to on_line line by line; with ATTOME_TASK=task in its
// environment and `dir` as its folder. Stops it, and every program it started, when `cancel` is set. Returns its exit code, or -1.
int run_agent_process(const fs::path &exe, const std::vector<std::wstring> &args, const fs::path &dir, const std::string &task,
                      const std::atomic<bool> &cancel, const std::function<void(const std::string &)> &on_line) {
  SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
  HANDLE out_read = nullptr, out_write = nullptr;
  if (!CreatePipe(&out_read, &out_write, &inherit, 0))
    return -1;
  SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = out_write;
  si.hStdError = out_write;
  si.hStdInput = nul;
  // A .cmd or .bat (a stand-in agent in the tests, an npm shim) runs through cmd.exe.
  const std::wstring ext = exe.extension().wstring();
  const bool script = _wcsicmp(ext.c_str(), L".cmd") == 0 || _wcsicmp(ext.c_str(), L".bat") == 0;
  std::wstring command;
  std::wstring program = exe.wstring();
  if (script) {
    wchar_t system[MAX_PATH] = {};
    GetSystemDirectoryW(system, MAX_PATH);
    program = std::wstring(system) + L"\\cmd.exe";
    command = L"cmd.exe /d /s /c \"" + quote_arg(exe.wstring());
    for (const std::wstring &a : args)
      command += L" " + quote_arg(a);
    command += L"\"";
  } else {
    command = quote_arg(exe.wstring());
    for (const std::wstring &a : args)
      command += L" " + quote_arg(a);
  }
  std::wstring env = environment_with(L"ATTOME_TASK", widen(task));
  // A job object: stopping the turn stops the agent program and what it started (its MCP server, its shells).
  HANDLE group = CreateJobObjectW(nullptr, nullptr);
  if (group) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(group, JobObjectExtendedLimitInformation, &limits, sizeof limits);
  }
  PROCESS_INFORMATION pi{};
  const std::wstring folder = dir.wstring();
  const BOOL ok = CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED, env.data(),
                                 folder.empty() ? nullptr : folder.c_str(), &si, &pi);
  CloseHandle(out_write);
  if (nul != INVALID_HANDLE_VALUE)
    CloseHandle(nul);
  if (!ok) {
    CloseHandle(out_read);
    if (group)
      CloseHandle(group);
    return -1;
  }
  if (group)
    AssignProcessToJobObject(group, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  std::string line;
  const auto drain = [&] {
    for (;;) {
      DWORD available = 0;
      if (!PeekNamedPipe(out_read, nullptr, 0, nullptr, &available, nullptr) || available == 0)
        return;
      char buffer[8192];
      DWORD got = 0;
      if (!ReadFile(out_read, buffer, DWORD(std::min<size_t>(sizeof buffer, available)), &got, nullptr) || got == 0)
        return;
      for (DWORD i = 0; i < got; ++i) {
        if (buffer[i] == '\n' || buffer[i] == '\r') {
          if (!line.empty())
            on_line(line);
          line.clear();
        } else {
          line += buffer[i];
        }
      }
    }
  };
  int code = -1;
  for (;;) {
    drain();
    if (cancel.load()) {
      if (group)
        TerminateJobObject(group, 1);
      TerminateProcess(pi.hProcess, 1);
      WaitForSingleObject(pi.hProcess, 2000);
      break;
    }
    if (WaitForSingleObject(pi.hProcess, 60) != WAIT_TIMEOUT) {
      drain();
      DWORD exit_code = 0;
      GetExitCodeProcess(pi.hProcess, &exit_code);
      code = int(exit_code);
      break;
    }
  }
  if (!line.empty())
    on_line(line);
  CloseHandle(pi.hProcess);
  CloseHandle(out_read);
  if (group)
    CloseHandle(group); // what the agent left running stops with it
  return code;
}

fs::path search_path(const wchar_t *name) {
  wchar_t found[MAX_PATH * 2] = {};
  if (SearchPathW(nullptr, name, nullptr, DWORD(std::size(found)), found, nullptr) > 0)
    return fs::path(found);
  return {};
}

fs::path this_program_dir() {
  wchar_t path[MAX_PATH * 2] = {};
  const DWORD n = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
  return n > 0 ? fs::path(std::wstring(path, n)).parent_path() : fs::path();
}
#endif

// The agent program: ATTOME_AGENT, or Claude Code where its installer puts it or on the PATH.
fs::path find_agent() {
  if (const char *given = std::getenv("ATTOME_AGENT"); given && *given)
    return to_path(given);
#if defined(_WIN32)
  if (fs::path p = search_path(L"claude.exe"); !p.empty())
    return p;
  for (const char *var : {"USERPROFILE", "APPDATA"})
    if (const char *home = std::getenv(var); home && *home) {
      std::error_code ec;
      for (const fs::path &p : {to_path(home) / ".local" / "bin" / "claude.exe", to_path(home) / "npm" / "claude.cmd"})
        if (fs::is_regular_file(p, ec))
          return p;
    }
  if (fs::path p = search_path(L"claude.cmd"); !p.empty())
    return p;
#endif
  return {};
}

} // namespace

Result<json> Engine::Impl::agent_status(const json &) {
  const fs::path exe = find_agent();
  std::error_code ec;
  const bool ready = !exe.empty() && fs::is_regular_file(exe, ec);
  json out = {{"ready", ready}, {"program", std::getenv("ATTOME_AGENT") ? "ATTOME_AGENT" : "claude"}, {"path", ready ? to_utf8(exe) : ""}};
#if !defined(_WIN32)
  out["ready"] = false;
  out["hint"] = "The Agent panel runs on Windows only so far.";
#else
  if (!ready)
    out["hint"] = "Install Claude Code (claude.com/claude-code) and sign in once in a terminal, or set ATTOME_AGENT to an agent program.";
#endif
  return out;
}

Result<json> Engine::Impl::agent_send(const json &params) {
  ATM_PROFILE_SCOPE("api.agent_send");
  ATM_TRY(Project *pr, project(params));
  ATM_TRY(const std::string *message, string_param(params, "message"));
  if (message->find_first_not_of(" \t\r\n") == std::string::npos)
    return bad_param("message", "is empty");
#if !defined(_WIN32)
  return fail(ErrorCode::Unsupported, "R_AGENT", "The Agent panel runs on Windows only so far.");
#else
  const fs::path exe = find_agent();
  std::error_code ec;
  if (exe.empty() || !fs::is_regular_file(exe, ec))
    return fail(ErrorCode::WorkerUnavailable, "R_AGENT_MISSING", "No agent program was found (Claude Code).", {},
                "Install Claude Code (claude.com/claude-code) and sign in once in a terminal, or set ATTOME_AGENT to an agent program.");
  const fs::path dir = agent_dir(*pr);
  fs::create_directories(dir, ec);
  // The conversation: the one named, or the latest, or a new one.
  std::string conversation = params.value("conversation", std::string());
  if (!conversation.empty() && !good_conversation_id(conversation))
    return bad_param("conversation", "is not a conversation of this project");
  if (conversation.empty() && !params.value("new", false)) {
    const auto all = conversations_of(*pr);
    if (!all.empty())
      conversation = all.front().first;
  }
  const bool fresh = conversation.empty();
  if (fresh)
    conversation = new_id("cv");
  const fs::path file = dir / (conversation + ".jsonl");
  if (!fresh && !fs::is_regular_file(file, ec))
    return fail(ErrorCode::NotFound, "R_AGENT", "There is no conversation \"" + conversation + "\" in this project.");
  const std::string key = to_utf8(file);
  if (auto it = agent_jobs.find(key); it != agent_jobs.end() && it->second->state.load() == Job::running)
    return fail(ErrorCode::ConflictingPatch, "R_AGENT_BUSY", "The agent is still answering in this conversation.", {},
                "Wait for it, or stop it with jobs.cancel {job_id: \"" + it->second->id + "\"}.");

  // The session of the agent program: made with the conversation, resumed once the program has started it.
  std::vector<json> events = fresh ? std::vector<json>{} : read_events(file);
  std::string session;
  bool resumable = false;
  int turn = 1;
  for (const json &e : events) {
    const std::string kind = e.value("kind", "");
    if (kind == "start")
      session = e.value("session", session);
    else if (kind == "session" && !e.value("session", "").empty()) {
      session = e.value("session", "");
      resumable = true;
    } else if (kind == "user")
      ++turn;
  }
  if (fresh || session.empty()) {
    session = new_uuid();
    std::string title = short_text(*message, 60);
    std::replace(title.begin(), title.end(), '\n', ' ');
    if (!append_event(file, {{"kind", "start"}, {"session", session}, {"title", title}, {"time", utc_now_iso8601()}}))
      return fail(ErrorCode::IoError, "R_AGENT", "The conversation could not be written in " + to_utf8(dir) + ".");
  }
  const std::string task = "agent_" + conversation.substr(conversation.size() > 8 ? conversation.size() - 8 : 0) + "_" + std::to_string(turn);
  json context = json::array();
  if (const auto c = params.find("context"); c != params.end() && c->is_array())
    for (const json &line : *c)
      if (line.is_string() && !line.get<std::string>().empty())
        context.push_back(line);
  append_event(file, {{"kind", "user"}, {"turn", turn}, {"text", *message}, {"context", context}, {"task", task}, {"time", utc_now_iso8601()}});

  std::string prompt;
  if (!context.empty()) {
    prompt = "[Context]\n";
    for (const json &line : context)
      prompt += "- " + line.get<std::string>() + "\n";
    prompt += "\n";
  }
  prompt += *message;
  std::string system = kAgentPrompt;
  system.replace(system.find("{project}"), 9, to_utf8(pr->dir));
  // Attome's MCP server: attome.exe beside the daemon (or beside this program), talking to this same engine.
  const fs::path attome = this_program_dir() / "attome.exe";
  json mcp = {{"mcpServers", {{"attome", {{"command", attome.generic_string()}, {"args", json::array({"mcp", "--stdio"})}}}}}};
  std::vector<std::wstring> args = {L"-p", L"--output-format", L"stream-json", L"--verbose", L"--tools", L"",
                                    L"--strict-mcp-config", L"--mcp-config", widen(mcp.dump()), L"--allowedTools", L"mcp__attome",
                                    L"--append-system-prompt", widen(system)};
  args.push_back(L"--disallowedTools");
  for (const char *tool : kNotForTheAgent)
    args.push_back(widen(std::string(kMcpPrefix) + tool));
  args.push_back(resumable ? L"--resume" : L"--session-id");
  args.push_back(widen(session));
  args.push_back(L"--"); // the message last, after "--": one that starts with '-' is not read as an option
  args.push_back(widen(prompt));

  auto job = std::make_shared<Job>();
  job->id = new_id("job");
  job->kind = "agent";
  job->output = key;
  job->units_total.store(1);
  job->detail = "The agent is answering";
  jobs[job->id] = job;
  agent_jobs[key] = job;
  job->thread = std::thread([job, exe, args, file, turn, task, conversation, dir = pr->dir] {
    prof::set_thread_name("atm-agent");
    bool done = false;
    std::deque<std::string> log; // the last lines that were not the stream: why the program stopped, when it did not say
    const int code = run_agent_process(exe, args, dir, task, job->cancel, [&](const std::string &line) {
      for (json &e : events_of(line, turn)) {
        if (e.value("kind", "") == "log") {
          log.push_back(e.value("text", ""));
          if (log.size() > 6)
            log.pop_front();
        }
        if (e.value("kind", "") == "done") {
          if (done)
            continue;
          done = true;
        }
        if (e.value("kind", "") == "tool") {
          std::lock_guard lock(job->mutex);
          job->detail = "The agent is calling " + e.value("name", "");
        }
        append_event(file, e);
      }
    });
    const bool cancelled = job->cancel.load();
    if (!done) {
      std::string why;
      for (const std::string &l : log)
        why += (why.empty() ? "" : "\n") + l;
      json e = {{"kind", "done"}, {"turn", turn}, {"ok", false}, {"stopped", cancelled}};
      e["text"] = cancelled ? "Stopped." : code < 0 ? "The agent program could not be started." : "The agent program stopped before it answered" + (why.empty() ? std::string(".") : ":\n" + why);
      append_event(file, e);
    }
    std::lock_guard lock(job->mutex);
    job->seconds = std::chrono::duration<double>(Clock::now() - job->started).count();
    job->result = {{"conversation", conversation}, {"turn", turn}, {"task", task}, {"exit_code", code}};
    job->units_done.store(1);
    job->detail = cancelled ? "Stopped" : "Answered";
    job->state.store(cancelled ? Job::cancelled : Job::done);
  });
  return json{{"job_id", job->id}, {"conversation", conversation}, {"turn", turn}, {"task", task}};
#endif
}

Result<json> Engine::Impl::agent_read(const json &params) {
  ATM_TRY(Project *pr, project(params));
  const auto all = conversations_of(*pr);
  std::string conversation = params.value("conversation", std::string());
  if (!conversation.empty() && !good_conversation_id(conversation))
    return bad_param("conversation", "is not a conversation of this project");
  if (conversation.empty() && !all.empty())
    conversation = all.front().first;
  json list = json::array();
  for (const auto &[id, when] : all) {
    std::string title;
    std::ifstream in(agent_dir(*pr) / (id + ".jsonl"), std::ios::binary);
    std::string first;
    if (std::getline(in, first))
      title = json::parse(first, nullptr, false).value("title", std::string());
    list.push_back({{"id", id}, {"title", title}});
  }
  json out = {{"conversation", conversation}, {"conversations", std::move(list)}, {"events", json::array()}, {"running", false}};
  if (conversation.empty())
    return out;
  const fs::path file = agent_dir(*pr) / (conversation + ".jsonl");
  const std::vector<json> events = read_events(file);
  const size_t after = size_t(std::max<int64_t>(0, params.value("after", int64_t(0))));
  for (size_t i = after; i < events.size(); ++i)
    out["events"].push_back(events[i]);
  out["count"] = events.size();
  if (auto it = agent_jobs.find(to_utf8(file)); it != agent_jobs.end()) {
    const bool running = it->second->state.load() == Job::running;
    out["running"] = running;
    if (running) {
      out["job_id"] = it->second->id;
      std::lock_guard lock(it->second->mutex);
      out["detail"] = it->second->detail;
    }
  }
  return out;
}

} // namespace atm::api
