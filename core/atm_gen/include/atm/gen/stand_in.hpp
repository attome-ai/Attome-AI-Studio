#pragma once
// Stand-ins: a simple figure for a person of the cast who has no 3D model of their own (docs/plans/world-and-3d-workspace.md,
// Step 5). A head with eyes and a nose (so it has a front), hair, a top, trousers or a skirt, shoes, each in its colour, in
// a pose. The guides a shot's first frame is made from draw it, so the picture gets the person's height, place and main
// colours; the pose is also said in the framing words, which is what makes the picture take it (FILM_LAB experiment 58).
//
// In the project, on a cast entry of the kind character (an entry with a model is drawn by its model instead):
//   "stand_in"?: {"height_m": 1.7 (0.4 to 2.5), "build": "slim" | "medium" | "broad", "hair": "none" | "short" | "shoulder" | "long",
//                 "top_length": "hip" | "knee" (a coat or a dress to the knees),
//                 "colours": {"skin", "hair", "top", "bottom", "shoes": "#rrggbb"}}   every field may be left out (defaults)
// and on a placement of a scene (world.hpp):
//   "pose"?: one of kPoses ("standing" when left out)
// Things and places (Step 7): a prop or a location without a model is drawn by a simple shape too, so a shot's guides show
// everything that is in it (where the bench is, how big):
//   prop:     "stand_in"?: {"shape": one of kThingShapes, "size_m": [width, height, depth] (0.02 to 50), "colour": "#rrggbb",
//                           "lamp"?: true (a post with a lamp on top)}        the front is +z (a car's is +x)
//   location: "stand_in"?: {"shape": "ground" | "room" | "street", "size_m": [width, height, depth] (0 to 200),
//                           "colours": {"ground", "floor", "walls", "road", "pavement": "#rrggbb"}}
// A shape is guessed once from the name and the description when the entry is made (guess_stand_in).
// The figure is written as a .glb under the project's .attome/stand_ins, named by a hash of the spec and the pose, so it
// is made once and the editor and the engine read the same file.

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "atm/gen/graph.hpp"

namespace atm::gen {

constexpr std::array<std::string_view, 7> kPoses{"standing", "walking", "sitting", "arms_crossed", "hand_raised", "hand_to_face", "looking_down"};
bool known_pose(std::string_view pose);
// The pose as words for the framing ("sitting", "with the right hand raised high"); empty for standing.
std::string pose_words(std::string_view pose);
// The pose as a sentence for the start of a prompt: "Mara sits on the bench.", "Mara looks down."; empty for standing.
// `seat`: what a sitting person sits on (a placed prop's name), or empty. A picture model takes a pose said first in the
// prompt and naming the seat, and mostly not one said at the end (FILM_LAB experiment 59).
std::string pose_sentence(std::string_view name, std::string_view pose, std::string_view seat = {});
// The pose for a list: "Hand raised".
std::string pose_label(std::string_view pose);

constexpr std::array<std::string_view, 9> kThingShapes{"box", "cylinder", "bench", "chair", "table", "post", "door", "car", "tree"};
constexpr std::array<std::string_view, 3> kPlaceShapes{"ground", "room", "street"};

// True when the entry is drawn by a stand-in: an entry of any kind without a 3D model.
bool uses_stand_in(const json &entry);
// The entry's stand-in with every field filled (the defaults where it gives none).
json stand_in_spec(const json &entry);
// What is wrong with a "stand_in" value as written above for an entry of this kind; empty when it is right. `path` gets the field's name.
std::string stand_in_problem(const json &stand_in, std::string *path = nullptr, std::string_view kind = "character");
// A thing's or a place's stand-in guessed from its name and description ("Lamp post", "a wooden bench"): shape, and size_m, lamp
// or colour when the words say them; {} when nothing is known (the defaults then). A person: {}.
json guess_stand_in(std::string_view kind, std::string_view name, std::string_view description);
// A thing's and a place's shapes as a .glb file's bytes, standing on y = 0 (a place's floor is at 0).
std::vector<uint8_t> thing_glb(const json &spec);
std::vector<uint8_t> place_glb(const json &spec);

// The figure as a .glb file's bytes: one mesh, one part (primitive) per colour, feet on y = 0, facing +z, in metres.
std::vector<uint8_t> stand_in_glb(const json &spec, std::string_view pose);
// The stand-in's file for this entry (and pose, for a person) in the project's folder, written when it is not there yet. Empty, with
// `error` set, when it cannot be written.
std::string stand_in_file(const std::filesystem::path &project_dir, const json &entry, std::string_view pose, std::string *error = nullptr);

} // namespace atm::gen
