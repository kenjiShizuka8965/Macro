#pragma once
// The neural renderer (first stage): a per-scene network that, from per-pixel features (world position, normal), gives
// the indirect light, divided by albedo - trained against the path tracer (RayTracingSettings::pathTrace +
// pathFeatures), then shading any view of that scene from the same features: colour = direct + albedo x network
// (the direct light stays exact: shadow rays). In the manner of neural radiance caching (Muller et al. 2021).
// Pretraining here is on the CPU; live fine-tuning on the GPU comes later.
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "macro/core/Math3D.hpp"
#include "macro/gfx/Frame.hpp"
#include "macro/gfx/lib/NeuralField.hpp"

namespace macro::gfx3d {

struct NeuralRenderModel {
    gfx::lib::Mlp mlp;
    Vec3 boundsMin{-10, -10, -10}, boundsMax{10, 10, 10}; ///< world positions map to [-1, 1] across these
    int octaves = 5;
    std::uint64_t version = 1;                             ///< bumped by training (the GPU copy follows)
    std::vector<std::uint32_t> words;                      ///< the weights as uploaded (kept: Storage keeps no copy)
};

/// A model for a scene inside `boundsMin`..`boundsMax`.
NeuralRenderModel MakeNeuralRenderModel(Vec3 boundsMin, Vec3 boundsMax, int octaves = 5, std::uint32_t hidden = 32, std::uint32_t hiddenLayers = 2);

/// Training samples: network inputs and targets (indirect light / albedo), one per pixel that shows a surface.
struct NeuralTrainingSet {
    std::vector<float> inputs, targets;
    std::size_t count = 0;
};
/// Adds a path-traced frame's pixels: its 4 feature images (PathFeature 0..3, RGBA floats) and its colour.
void AddNeuralSamples(NeuralTrainingSet& set, const NeuralRenderModel& model, const std::array<std::span<const float>, 4>& features, std::span<const float> colour);

/// `steps` Adam steps on random batches of `batch` samples; returns the last steps' mean loss.
float TrainNeural(NeuralRenderModel& model, const NeuralTrainingSet& set, int steps, int batch = 1024, float learningRate = 2e-3f, std::uint32_t seed = 1);

/// Shades a view from its feature images (PathFeature 0..3 of the same frame): direct + albedo x network; sky pixels
/// show `sky`.
gfx::Image NeuralShade(gfx::FrameBuilder& f, NeuralRenderModel& model, const std::array<gfx::Image, 4>& features, Vec3 sky, const std::string& name);
/// The same with the weights already on the GPU (gfx::lib::MlpGpuTrainer::Record / Weights): nothing uploaded.
gfx::Image NeuralShade(gfx::FrameBuilder& f, const NeuralRenderModel& model, gfx::StorageBuffer weights, const std::array<gfx::Image, 4>& features, Vec3 sky,
                       const std::string& name);
/// GPU training: a trainer for `model`'s network fed with `set` (then Record steps each frame; the CPU copy of the
/// weights is not updated - shade with the trainer's buffer).
gfx::lib::MlpGpuTrainer MakeNeuralGpuTrainer(const NeuralRenderModel& model, const NeuralTrainingSet& set, const std::string& name, std::uint32_t batch = 512);

} // namespace macro::gfx3d
