#pragma once
// The World of a project: scenes that place the entries of the cast (cast.hpp) in 3D, and the shots that look at a scene.
// A scene holds the blocking: where each person and thing stands, which way it faces, and the set it is in. A shot is a
// camera on that scene, so every shot of one scene shows the same people in the same places: what keeps cuts consistent.
// The size of an entry is not here: it is the scale of its 3D model, the same in every scene.
//
// In the project (lengths in metres; y is up, as in glTF; a turn is degrees around the up axis, counter-clockwise seen
// from above, 0 facing +z, towards a camera at the default place):
//   "scenes": {"scn_…": {"name": "Harbour at night",
//                        "set"?: "chr_…": the location entry of the cast it happens in,
//                        "placements": {"plc_…": {"entry": "chr_…", "position": [x, y, z], "turn": degrees, "pose"?: a pose,
//                                                 "end"?: {"position"?, "turn"?, "pose"?}: where it is when the scene's action
//                                                 ends (Step 10; what it leaves out stays as at the start)}},
//                        "shots": {"sht_…": {"name": "Wide",
//                                            "camera": {"position": [x, y, z], "target": [x, y, z], "lens_mm": 35},
//                                            "camera_end"?: the same: where a camera that moves in the shot ends (Step 9),
//                                            "span"?: [from, to]: the part of the scene's action the shot shows (0 to 1,
//                                                     from < to; [0, 1] when left out)}},
//                        "shot_order": ["sht_…", …]}},
//   "scene_order": ["scn_…", …]
//   One entry may stand in a scene more than once (two chairs of one prop); each placement has its own ID.
//   lens_mm is the focal length on a full-frame (36 x 24 mm) camera: 35 is a normal view, 85 a portrait, 18 wide.

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "atm/gen/graph.hpp"

namespace atm::gen {

constexpr double kDefaultLensMm = 35.0;
constexpr double kMinLensMm = 4.0, kMaxLensMm = 1200.0;

// The scene with this ID, or else with this name (letter case does not matter); empty when there is none.
std::string scene_id(const json &scenes, std::string_view id_or_name);

// Where a shot is: its scene's ID and its own. Found by its ID, or by its name when one shot in the project has it
// (`scene`, when given, an ID or name, limits the search to that scene). Both empty when there is none; `ambiguous`
// is set when several shots have the name.
struct ShotRef {
  std::string scene, shot;
};
ShotRef find_shot(const json &scenes, std::string_view id_or_name, std::string_view scene, bool *ambiguous = nullptr);

// The camera a new shot gets when none is given: 1.6 m high, 6 m in front of the middle of the scene (+z), looking at
// 1.2 m above the middle, with a 35 mm lens.
json default_camera();

// What a shot's clip is made from, as one text: the shot's camera and prompt, the scene's set and placements, and the
// models of what is placed. A clip keeps a hash of it (shot.generate); when it differs, the shot changed since.
std::string shot_layout(const json &scene, const json &shot, const json &cast);

// A lens's vertical field of view in radians: its focal length on a full-frame camera, 36 mm across the frame's width,
// for a frame of this aspect (width / height).
double lens_fov_y(double lens_mm, double aspect);

// A camera that moves in its shot: where it is at `t` (0 the start, `camera`; 1 the end, `camera_end`), as a camera
// {position, target, lens_mm}. The path is straight, or an arc round the target when the target stays (within 5 cm) and the
// distance to it on the ground stays within 10 % (an orbit does not cut through what it circles). The lens changes evenly in its
// field of view. Without camera_end: `camera` (with the default's fields it lacks) at every t.
json camera_at(const json &shot, double t);
bool camera_moves(const json &shot);
bool camera_arcs(const json &shot);

// The move in the words of film, for a prompt: "The camera slowly pushes in and cranes up." Push in / pull back, track left /
// right, crane up / down, arc round to the left / right, pan and tilt (it turns where it stands), zoom in / out (the lens);
// "slowly" when it covers under 0.6 m (or 12 degrees) a second over `seconds`. Empty when the camera does not move.
std::string camera_move_words(const json &shot, double seconds);

// The scene's action (Step 10): every placement with an `end` goes from its start to its end over 0..1, together. A person walks
// there on the ground (facing the way they walk, in the walking pose), then turns, then takes the end's pose; each part takes a
// share of the time (the walk its length at 1.2 m/s, a turn 0.6, a pose 1.0). An end with no turn faces the way the walk went.
// A shot shows the part `shot_span` of it.
// Where a placement is at `t`: {"position", "turn", "pose"}.
json placement_at(const json &placement, double t);
bool placement_moves(const json &placement);
// The shot's span, [0, 1] when it has none; and the action time at `t` of the shot (0 its start, 1 its end).
std::array<double, 2> shot_span(const json &shot);
double action_time(const json &shot, double t);
// Something in the scene moves during the shot's span; the shot moves when its camera or the action does.
bool action_moves(const json &scene, const json &shot);
bool shot_moves(const json &scene, const json &shot);
// The action during the shot, in words for a prompt, one sentence a person: "Mara walks to the bench and sits down on it."
// Walks slowly / walks / hurries / runs from the speed (under 0.8, 1.8, 3 m/s) over `seconds`; to a placed thing when the walk
// ends within 1 m of it, else by the shot's start camera (towards the camera, away from it, across the frame from left to right);
// a turn over 45 degrees (turns left / right / round); the pose change (sits down, stands up, crosses the arms, ...).
std::string action_words(const json &scene, const json &shot, const json &cast, double seconds);
// What will look rushed in the shot, in words for the user: a walk over 3 m/s, a pose change in under a second.
std::vector<std::string> action_warnings(const json &scene, const json &shot, const json &cast, double seconds);
// The spans that split the action over the shots of a scene in order: equal parts, {shot ID: [from, to]}.
json split_action(const json &scene);

// The shots of a scene in their order: `shot_order` first (the IDs that are shots), then any shot it leaves out.
std::vector<std::string> shots_in_order(const json &scene);

// What is likely to look wrong at each cut between two neighbouring shots of a scene (in `shots_in_order`), for a frame
// of this aspect. Each is {"before": shot ID, "after": shot ID, "kind", "text"}; kinds:
//   "line": with two or more people placed, the two cameras on the two sides of the line through the first two of them (they
//           swap sides on screen);
//   "jump": the two cameras almost the same (under 0.5 m apart, lenses within 1.3 times, looking within 15 degrees);
//   "missing": a person in the frame of the shot before, not in this one, and back in the shot after it;
//   "repeat": both show a part of the scene's action where someone moves, the same part (their spans overlap): the walk twice.
// Words for the user and the agent; nothing is refused.
json scene_cuts(const json &scene, const json &cast, double aspect);

// Rule G_WORLD for what is not written as above: a scene with no name or the name of another, a set that is not a
// location of the cast, a placement whose entry is not in the cast, a position that is not three numbers, a turn
// that is not a number, a shot with no name or the name of another shot of its scene, a camera without a position and
// a target three numbers each, at the same place, or a lens outside 4 to 1200 mm.
void check_world(const json &scenes, const json &cast, std::vector<Problem> &out);

} // namespace atm::gen
