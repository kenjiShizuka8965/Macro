#pragma once
// Animation graphs as data: a JSON file (e.g. game://anim/hero.animgraph.json) builds the same nodes as code
// (AnimGraph.hpp), so designers can change states, blends and timings without recompiling.
//
//   {
//     "root": "main",                          // the node the Animator runs
//     "rootMotion": "Hips",                    // optional: bone whose horizontal motion becomes Animator::rootDelta
//     "params": {"speed": 0, "grounded": true}, // optional defaults (numbers, booleans)
//     "nodes": {
//       "idle":   {"clip": "Idle"},                                  // a model animation (speed, loop optional)
//       "move":   {"blend1d": "speed", "points": [[0, "idle"], [1.5, {"clip": "Walk"}], [4, {"clip": "Run"}]]},
//       "strafe": {"blend2d": ["vx", "vy"], "points": [[0, 0, "idle"], [0, 1, {"clip": "Walk"}], [1, 0, {"clip": "StrafeR"}]]},
//       "ground": {"states": [{"name": "Move", "node": "move"}, {"name": "Jump", "node": {"clip": "Jump", "loop": false}}],
//                  "transitions": [{"from": "Move", "to": "Jump", "when": ["trigger jump"], "duration": 0.1},
//                                  {"from": "Jump", "to": "Move", "exitTime": 0.9},
//                                  {"from": "any",  "to": "Move", "when": ["grounded", "speed > 0.1"]}]},
//       "main":   {"base": "ground", "layers": [{"node": {"clip": "Wave"}, "weightParam": "waving", "mask": "RightShoulder"},
//                                               {"node": {"clip": "Breathe"}, "additive": true, "reference": "Breathe"}]}
//     }
//   }
//
// Wherever a node goes, write either the name of an entry in "nodes" or the node itself. Each use is its own instance
// (its own playback time). Conditions: "p > 1", "p < 1", "p" (true), "!p" (false), "trigger p". The first state is the
// entry state; "from": "any" = from every state. Layer "mask": a bone name (it and its children). Names of clips and
// bones are checked against the model: a typo is an error naming the choices, not a silent rest pose.
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/anim/AnimGraph.hpp"

namespace macro::anim {

struct AnimGraphFile {
    NodePtr root;
    Params params;           ///< defaults from "params" (copy into Animator::params)
    int rootMotionBone = -1;
    /// Every state machine built, by its name in "nodes" (first use), for debug views and tests.
    std::vector<std::pair<std::string, std::shared_ptr<StateMachine>>> machines;

    std::shared_ptr<StateMachine> Machine(std::string_view name) const {
        for (const auto& [n, m] : machines) {
            if (n == name) { return m; }
        }
        return nullptr;
    }
    /// An Animator ready to run (skeleton, root, parameters and root motion set).
    Animator MakeAnimator(const Skeleton& skeleton) const;
};

/// Builds a graph from JSON text for `model` (its animations) and `skeleton` (its bones). nullopt + `error`
/// ("nodes.move.points[1]: unknown animation 'Wlak' (model has: Idle, Walk, Run)") on any problem.
std::optional<AnimGraphFile> LoadAnimGraph(std::string_view json, const gltf::Model& model, const Skeleton& skeleton, std::string* error = nullptr);

} // namespace macro::anim
