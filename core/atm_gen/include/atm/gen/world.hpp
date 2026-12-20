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
//                                                     from < to; [0, 1] when left out),
//                                            "lines"?: ["lin_…", …]: the scene's lines this shot carries (Step 11)}},
//                        "shot_order": ["sht_…", …],
//                        "lines"?: [{"id": "lin_…", "who": "plc_…", "text": "…", "tone"?, "language"?, "to"?: "plc_…"}, …]:
//                                  what the people say, in order (Step 11; to: who it is said to)}},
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
// Paths and things (Step 13): an end may have `via` (up to 8 ground points walked through in order, straight legs between them),
// `take` (a thing placed in the scene, picked up on the way: the walk stops 0.8 s at the point of the path nearest to it) and
// `leave` ("put": puts down what it has, on the thing within 1 m of the end, else on the ground in front; {"give": person}: hands it
// to them). A person's `holds` is a thing in the hand from the start; one thing at a time. The parts: walk (with the stop), turn,
// hand (put or give, 1 s), pose.
// Where a person (or a placement read as one) is at `t`: {"position", "turn", "pose"}.
json placement_at(const json &scene, const json &placement, double t);
// Where a thing is at `t`: {"position", "turn", "held_by"?: the person whose right hand has it, "put_on"?: what it was put down on
// (null: the ground)}; its own position while nobody has taken it.
json thing_at(const json &scene, const json &cast, const std::string &placement, double t);
// Either of the two by the placement's kind (a person by placement_at, anything else by thing_at, with its own pose); null when
// it is not placed.
json where_at(const json &scene, const json &cast, const std::string &placement, double t);
// The thing a person has in the hand at `t`, by its placement ID; empty when none.
std::string held_by(const json &scene, const json &cast, const std::string &person, double t);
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
// a turn over 45 degrees (turns left / right / round); the pose change (sits down, stands up, crosses the arms, ...). A path is said
// by what it passes ("walks round the table", "walks past the lamp"), else leg by leg ("towards the camera, then to the left"); the
// hands in their order ("picks up the cup from the table", "puts the cup down on the bench", "hands the bag to Tomas").
std::string action_words(const json &scene, const json &shot, const json &cast, double seconds);
// What will look rushed in the shot, in words for the user: a walk over 3 m/s, a pose change in under a second, a pick up in
// under 0.75 s or a put or a give in under 0.8 s (Step 13); and a give between two more than 1.2 m apart then.
std::vector<std::string> action_warnings(const json &scene, const json &shot, const json &cast, double seconds);
// The spans that split the action over the shots of a scene in order: equal parts, {shot ID: [from, to]}.
json split_action(const json &scene);

// People who talk (Step 11). The scene's lines a shot carries, in the scene's order (IDs it names that are not lines are left out).
json shot_lines(const json &scene, const json &shot);
// The sound a shot keeps: its "sound" when set; else "model" when it carries lines (the voices are the model's sound), "none" when not.
std::string shot_sound(const json &scene, const json &shot);
// How long a shot with these lines should be: their words at 2.6 a second, 0.4 s between two lines and 1 s more, at least 4 s,
// rounded up to half a second; 0 without lines. (A shot longer than its lines fills itself with made-up words: skill film.)
double lines_seconds(const json &lines);
// Who a line is said to: its `to`, else the other person in the scene the speaker faces most (within 90 degrees), else the
// nearest other person; empty when the speaker is alone. Where they are is taken at the action's time `t` (Step 10).
std::string listener_of(const json &scene, const json &cast, const json &line, double t = 0.0);
// The talk in a shot, for the structured prompt MiniMax H3 reads (gen.dialogue_prompt), from where everyone is at the shot's start:
//   {"subjects": [{"placement", "entry", "name", "in_frame", "side": "left" | "middle" | "right", "distance_m"}]: the people in the
//                 frame, then the speakers who are not (heard from off screen), in this order as <Subject 1>, <Subject 2>, ...,
//    "lines": [{"subject": N, "text", "tone"?, "language"?}],
//    "talk": who looks at whom and speaks, a listener nearer the camera at the edge of the frame and out of focus, a listener out of
//            the frame said by the side the speaker looks to, a voice from off screen, and who does not speak}.
// Empty subjects and lines when the shot carries no lines.
json shot_dialogue(const json &scene, const json &shot, const json &cast, double aspect);
// What will not work in the shot's talk, in words for the user (nothing is refused): more than three lines, more than three
// speakers, a speaker without a voice sample, a speaker who faces away from the one they talk to, lines longer than one shot of
// the model (14 s), and with `seconds` over 0 (the length asked) a length too short or too long for the lines.
std::vector<std::string> line_warnings(const json &scene, const json &shot, const json &cast, double seconds);
// The lines shared out over the shots of a scene in order: runs of one speaker, so that a new speaker starts a new shot where
// there are enough shots; {shot ID: [line IDs]} for every shot (an empty list for a shot that gets none).
json split_lines(const json &scene);

// A camera that follows someone (Step 12). A shot may have `follow`: {who: [placement IDs], how: "move" | "turn"}. "move" (the
// default): the camera keeps its place relative to the middle of them, carried along their walk (its target too). "turn": it stays
// where it stands and turns on the ground so they keep their place across the frame (a pan to follow). A shot with follow has no
// camera_end. Where the camera is at `t` of the shot, the follow included (else as camera_at(shot, t)):
json camera_at(const json &scene, const json &shot, double t);
bool camera_follows(const json &shot);
// The follow in the words of film, for a prompt: "The camera tracks alongside Mara, keeping the same distance." By where the camera
// starts from the walk's way: ahead (within 50 degrees) "moves backwards ahead of ..., leading the walk", behind "follows behind",
// else "tracks alongside"; "turn": "stays in place and pans to follow"; "as they walk side by side" for two who keep within 1.5 m;
// "slowly" under 0.8 m/s. Empty when nobody followed walks in the shot.
std::string camera_follow_words(const json &scene, const json &shot, const json &cast, double seconds);
// How long the shot's part of the action takes at its own pace (the longest of the people's: a walk at 1.2 m/s, a turn 0.6 s, a pose 1 s).
double walk_seconds(const json &scene, const json &shot);
// The length shot.generate gives a shot when none is asked: the action's time (walk_seconds, rounded up to the half second, 3 to 15 s;
// 5 s when nobody moves); with lines, the longer of the lines and the action (Step 12 c, Step 14d).
double shot_seconds(const json &scene, const json &shot);
// What will not work in the follow and the walk-and-talk, in words for the user: following people who do not walk in the shot, a
// camera that stays and turns with someone who comes within 1 m of it, lines that need more than 2 s longer than the walk.
std::vector<std::string> follow_warnings(const json &scene, const json &shot, const json &cast, double seconds);

// Keyframes (Step 15): the moments of a shot worth showing the video model as a picture, because words alone are not followed
// there (FILM_LAB 66, 67): a person who walks in the shot and is, as its camera sees it, behind a thing standing on the ground
// (a prop 40 cm high or more that nobody carries): farther from the camera than it and in line with it. For each such stretch the
// time she is most in line with it, none in the first or last second of the shot; at most 2 a shot, the most hidden first, then in
// time order: [{"t": 0..1 of the shot, "seconds", "who": placement, "behind": placement, "words": "Mara, walking, is behind the table,
// half hidden by it."}]. Step 16: none for someone who starts on the far side of the thing, near it (said in `notes`); with `lead`, before
// the first one a lead-in halfway from the start of her walk, when that is 1.5 s or more ("lead": true, "words": "Mara, walking towards
// the table."); at most 3 in all.
json keyframe_times(const json &scene, const json &shot, const json &cast, double seconds, bool lead = true, std::vector<std::string> *notes = nullptr);

// The shots of a scene in their order: `shot_order` first (the IDs that are shots), then any shot it leaves out.
std::vector<std::string> shots_in_order(const json &scene);

// What is likely to look wrong at each cut between two neighbouring shots of a scene (in `shots_in_order`), for a frame
// of this aspect. Each is {"before": shot ID, "after": shot ID, "kind", "text"}; kinds:
//   "line": with two or more people placed, the two cameras on the two sides of the line between two of them (they swap sides
//           on screen): the speaker and listener of the first line the two shots carry, else the first two people placed;
//   "jump": the two cameras almost the same (under 0.5 m apart, lenses within 1.3 times, looking within 15 degrees);
//   "missing": a person in the frame of the shot before, not in this one, and back in the shot after it;
//   "repeat": both show a part of the scene's action where someone moves, the same part (their spans overlap): the walk twice;
//   "line_twice": both carry the same line (Step 11): it is said twice.
// Words for the user and the agent; nothing is refused.
json scene_cuts(const json &scene, const json &cast, double aspect);

// Rule G_WORLD for what is not written as above: a scene with no name or the name of another, a set that is not a
// location of the cast, a placement whose entry is not in the cast, a position that is not three numbers, a turn
// that is not a number, a shot with no name or the name of another shot of its scene, a camera without a position and
// a target three numbers each, at the same place, or a lens outside 4 to 1200 mm.
void check_world(const json &scenes, const json &cast, std::vector<Problem> &out);

} // namespace atm::gen
