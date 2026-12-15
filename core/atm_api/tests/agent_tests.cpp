// The editor's Agent panel (docs/plans/world-and-3d-workspace.md, Step 6): a turn is one task that one Undo takes back, and agent.send /
// agent.read run a stand-in agent program (a .cmd that prints Claude Code's stream) and keep the conversation in the project folder.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#include "atm/api/engine.hpp"
#include "atm/base/id.hpp"

using atm::api::Engine;
using atm::api::json;
namespace fs = std::filesystem;

namespace {

json ok(Engine &e, const char *tool, json params) {
  auto r = e.call(tool, params);
  INFO(tool << ": " << (r ? "" : r.error().message));
  REQUIRE(r);
  return *r;
}

struct Temp {
  fs::path dir = fs::temp_directory_path() / atm::new_id("attome-agent");
  Temp() { fs::create_directories(dir); }
  ~Temp() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

#if defined(_WIN32)
struct AgentEnv { // ATTOME_AGENT for one test
  explicit AgentEnv(const fs::path &program) { _putenv_s("ATTOME_AGENT", program.string().c_str()); }
  ~AgentEnv() { _putenv_s("ATTOME_AGENT", ""); }
};

void write(const fs::path &path, const std::string &text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
}

std::string wait_job(Engine &e, const std::string &job) {
  for (int i = 0; i < 400; ++i) {
    const json j = ok(e, "jobs.get", {{"job_id", job}});
    if (j["state"] != "running")
      return j["state"];
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return "running";
}

json kinds(const json &events) {
  json out = json::array();
  for (const json &ev : events)
    out.push_back(ev.value("kind", ""));
  return out;
}
#endif

} // namespace

TEST_CASE("agent: the edits of one task are undone and redone together", "[agent]") {
  Temp t;
  Engine e(atm::api::EngineConfig{});
  const std::string project = (t.dir / "Turn.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}});
  ok(e, "character.create", {{"project", project}, {"name", "Before"}});
  // A turn: three calls with one task_id; scene.create makes its edit through the engine's own patch, which joins the task too.
  ok(e, "character.create", {{"project", project}, {"name", "Mio"}, {"task_id", "agent_t_1"}});
  ok(e, "character.create", {{"project", project}, {"name", "Bob"}, {"task_id", "agent_t_1"}});
  ok(e, "scene.create", {{"project", project}, {"name", "Pier"}, {"place", json::array({{{"entry", "Mio"}}})}, {"task_id", "agent_t_1"}});
  ok(e, "character.create", {{"project", project}, {"name", "After"}});
  const json hist = ok(e, "history.list", {{"project", project}});
  int in_task = 0;
  for (const json &cs : hist["changesets"])
    in_task += cs.value("task", "") == "agent_t_1";
  CHECK(in_task == 3);
  const auto names = [&] {
    std::vector<std::string> out;
    const json cast = ok(e, "character.list", {{"project", project}})["cast"];
    for (const json &c : cast)
      out.push_back(c["name"]);
    return out;
  };
  // An edit without a task is still one step.
  CHECK(ok(e, "project.undo", {{"project", project}, {"whole_task", true}})["undone"].size() == 1);
  CHECK(names() == std::vector<std::string>{"Before", "Mio", "Bob"});
  // The turn goes back in one step, and comes again in one.
  CHECK(ok(e, "project.undo", {{"project", project}, {"whole_task", true}})["undone"].size() == 3);
  CHECK(names() == std::vector<std::string>{"Before"});
  CHECK(ok(e, "scene.list", {{"project", project}})["scenes"].empty());
  CHECK(ok(e, "project.redo", {{"project", project}, {"whole_task", true}})["redone"].size() == 3);
  CHECK(names() == std::vector<std::string>{"Before", "Mio", "Bob"});
  CHECK(ok(e, "scene.list", {{"project", project}})["scenes"].size() == 1);
  // Without whole_task Undo is one edit, as before.
  CHECK(ok(e, "project.undo", {{"project", project}})["undone"].size() == 1);
  CHECK(ok(e, "scene.list", {{"project", project}})["scenes"].empty());
  // A call without a task_id after one with it does not inherit it.
  ok(e, "character.create", {{"project", project}, {"name", "Later"}});
  CHECK(ok(e, "history.list", {{"project", project}, {"limit", 1}})["changesets"].back().value("task", "x").empty());
}

#if defined(_WIN32)
TEST_CASE("agent: a turn runs the agent program and keeps the conversation", "[agent]") {
  Temp t;
  Engine e(atm::api::EngineConfig{});
  const std::string project = (t.dir / "Chat.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}});

  // A stand-in for Claude Code: its stream-json lines, the turn's task from ATTOME_TASK, and a line that is not JSON (stderr).
  const fs::path fake = t.dir / "fake agent.cmd";
  write(fake, "@echo off\r\n"
              "echo {\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"s-1\"}\r\n"
              "echo {\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"task %ATTOME_TASK%\"},"
              "{\"type\":\"tool_use\",\"id\":\"tu1\",\"name\":\"mcp__attome__scene_update\",\"input\":{\"scene\":\"Pier\"}}]}}\r\n"
              "echo {\"type\":\"user\",\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"tu1\",\"content\":"
              "[{\"type\":\"text\",\"text\":\"moved\"},{\"type\":\"image\"}]}]}}\r\n"
              "1>&2 echo a line on stderr\r\n"
              "echo {\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"Done.\",\"num_turns\":2,"
              "\"session_id\":\"s-1\",\"total_cost_usd\":0.01}\r\n");
  AgentEnv env(fake);
  const json status = ok(e, "agent.status", json::object());
  CHECK(status["ready"] == true);
  CHECK(status["program"] == "ATTOME_AGENT");

  const json sent = ok(e, "agent.send", {{"project", project}, {"message", "Put Mio on the bench."}, {"context", json::array({"Workspace: World", ""})}});
  const std::string conversation = sent["conversation"];
  CHECK(sent["turn"] == 1);
  CHECK(wait_job(e, sent["job_id"]) == "done");
  CHECK(fs::is_regular_file(fs::path(project) / ".attome" / "agent" / (conversation + ".jsonl")));

  json read = ok(e, "agent.read", {{"project", project}});
  CHECK(read["conversation"] == conversation);
  CHECK(read["running"] == false);
  const json &ev = read["events"];
  CHECK(kinds(ev) == json::array({"start", "user", "session", "text", "tool", "result", "log", "done"}));
  CHECK(ev[1]["text"] == "Put Mio on the bench.");
  CHECK(ev[1]["context"] == json::array({"Workspace: World"})); // empty lines are left out
  CHECK(ev[1]["task"] == sent["task"]);
  CHECK(ev[3]["text"] == "task " + sent["task"].get<std::string>()); // the program got the turn's task
  CHECK(ev[4]["name"] == "scene.update");
  CHECK(ev[4]["input"]["scene"] == "Pier");
  CHECK(ev[5]["ok"] == true);
  CHECK(ev[5]["text"] == "moved");
  CHECK(ev[5]["images"] == 1);
  CHECK(ev[6]["text"] == "a line on stderr");
  CHECK(ev[7]["ok"] == true);
  CHECK(ev[7]["text"] == "Done.");
  CHECK(ev[7]["steps"] == 2);
  for (size_t i = 1; i < ev.size(); ++i)
    CHECK(ev[i]["turn"] == 1);
  CHECK(ok(e, "agent.read", {{"project", project}, {"after", 6}})["events"].size() == 2);

  // The next message continues the conversation; new: true starts another, which is then the latest.
  const json second = ok(e, "agent.send", {{"project", project}, {"message", "And make it night."}});
  CHECK(second["conversation"] == conversation);
  CHECK(second["turn"] == 2);
  CHECK(second["task"] != sent["task"]);
  CHECK(wait_job(e, second["job_id"]) == "done");
  CHECK(ok(e, "agent.read", {{"project", project}})["events"].size() == 15); // one start, then seven events a turn
  const json other = ok(e, "agent.send", {{"project", project}, {"message", "Something else."}, {"new", true}});
  CHECK(other["conversation"] != conversation);
  CHECK(wait_job(e, other["job_id"]) == "done");
  read = ok(e, "agent.read", {{"project", project}});
  CHECK(read["conversation"] == other["conversation"]);
  REQUIRE(read["conversations"].size() == 2);
  CHECK(read["conversations"][0]["title"] == "Something else.");
  CHECK(ok(e, "agent.read", {{"project", project}, {"conversation", conversation}})["count"] == 15);

  // Names that are not a conversation of the project.
  CHECK_FALSE(e.call("agent.read", {{"project", project}, {"conversation", "..\\x"}}));
  CHECK_FALSE(e.call("agent.send", {{"project", project}, {"message", "hi"}, {"conversation", "cv_none"}}));
  CHECK_FALSE(e.call("agent.send", {{"project", project}, {"message", "  "}}));
}

TEST_CASE("agent: a program that stops without answering, and Stop", "[agent]") {
  Temp t;
  Engine e(atm::api::EngineConfig{});
  const std::string project = (t.dir / "Stop.attome").string();
  ok(e, "project.create", {{"path", project}, {"rate", "24"}});
  {
    const fs::path fake = t.dir / "signed_out.cmd";
    write(fake, "@echo off\r\necho Invalid API key. Please run /login\r\nexit /b 1\r\n");
    AgentEnv env(fake);
    const json sent = ok(e, "agent.send", {{"project", project}, {"message", "hello"}});
    CHECK(wait_job(e, sent["job_id"]) == "done");
    const json ev = ok(e, "agent.read", {{"project", project}})["events"];
    REQUIRE(ev.size() >= 2);
    CHECK(ev.back()["kind"] == "done");
    CHECK(ev.back()["ok"] == false);
    CHECK(ev.back()["text"].get<std::string>().find("Please run /login") != std::string::npos);
  }
  {
    const fs::path fake = t.dir / "slow.cmd";
    write(fake, "@echo off\r\necho {\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"s-2\"}\r\nping -n 30 127.0.0.1 >nul\r\n");
    AgentEnv env(fake);
    const json sent = ok(e, "agent.send", {{"project", project}, {"message", "slow"}, {"new", true}});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const json busy = ok(e, "agent.read", {{"project", project}});
    CHECK(busy["running"] == true);
    CHECK(busy["job_id"] == sent["job_id"]);
    auto again = e.call("agent.send", {{"project", project}, {"message", "again"}});
    REQUIRE_FALSE(again);
    CHECK(again.error().rule == "R_AGENT_BUSY");
    const auto start = std::chrono::steady_clock::now();
    ok(e, "jobs.cancel", {{"job_id", sent["job_id"]}});
    CHECK(wait_job(e, sent["job_id"]) == "cancelled");
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5)); // the ping under cmd.exe stopped with it
    const json ev = ok(e, "agent.read", {{"project", project}})["events"];
    CHECK(ev.back()["kind"] == "done");
    CHECK(ev.back()["stopped"] == true);
    CHECK(ev.back()["text"] == "Stopped.");
  }
  {
    AgentEnv env(t.dir / "missing.exe");
    CHECK(ok(e, "agent.status", json::object())["ready"] == false);
    auto r = e.call("agent.send", {{"project", project}, {"message", "hi"}});
    REQUIRE_FALSE(r);
    CHECK(r.error().rule == "R_AGENT_MISSING");
  }
}
#endif
