#pragma once
// GGUF (llama.cpp / ggml model files): header, key/value metadata and the tensor table, read from memory (a mapped or
// loaded file) without copying tensor data. Tensors keep ggml's type ids; lib/gfx/lib/Dtypes.hpp reads the block
// formats on the GPU (QuantFormat) and the plain types (Dtype). Spec: ggml/docs/gguf.md (version 3; 2 also read).
//
//   GgufFile f;
//   if (ParseGguf(bytes, f, &error)) {
//       const GgufTensor* t = f.Find("blk.0.attn_q.weight");      // t->type, t->dims, t->data (points into bytes)
//       std::string arch = f.String("general.architecture");
//   }
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace macro {

/// ggml tensor types (ggml.h GGML_TYPE_*): the ones GGUF files use today.
enum class GgmlType : std::uint32_t {
    F32 = 0, F16 = 1, Q4_0 = 2, Q4_1 = 3, Q5_0 = 6, Q5_1 = 7, Q8_0 = 8, Q8_1 = 9, Q2_K = 10, Q3_K = 11, Q4_K = 12, Q5_K = 13, Q6_K = 14,
    Q8_K = 15, IQ2_XXS = 16, IQ2_XS = 17, IQ3_XXS = 18, IQ1_S = 19, IQ4_NL = 20, IQ3_S = 21, IQ2_S = 22, IQ4_XS = 23, I8 = 24, I16 = 25,
    I32 = 26, I64 = 27, F64 = 28, IQ1_M = 29, BF16 = 30, TQ1_0 = 34, TQ2_0 = 35, MXFP4 = 39, NVFP4 = 40,
};
const char* GgmlTypeName(GgmlType t);
/// Elements per block and bytes per block (1 and the element size for plain types); 0 for types this table lacks.
std::uint32_t GgmlBlockElements(GgmlType t);
std::uint32_t GgmlBlockBytes(GgmlType t);

using GgufArray = std::vector<std::variant<std::uint64_t, std::int64_t, double, bool, std::string>>;
using GgufValue = std::variant<std::uint64_t, std::int64_t, double, bool, std::string, GgufArray>;

struct GgufTensor {
    std::string name;
    std::vector<std::uint64_t> dims; ///< innermost first (ggml order: dims[0] is the row length)
    GgmlType type = GgmlType::F32;
    std::uint64_t offset = 0;        ///< from the start of the data section
    std::span<const std::uint8_t> data; ///< the tensor's bytes inside the parsed buffer
    std::uint64_t Elements() const;
};

struct GgufFile {
    std::uint32_t version = 0;
    std::uint32_t alignment = 32;
    std::vector<std::pair<std::string, GgufValue>> metadata; ///< in file order
    std::vector<GgufTensor> tensors;
    const GgufTensor* Find(std::string_view name) const;
    const GgufValue* Value(std::string_view key) const;
    std::string String(std::string_view key) const;                ///< "" if missing / not a string
    std::uint64_t Unsigned(std::string_view key, std::uint64_t fallback = 0) const;
};

/// Parses `bytes` (the whole file). Tensor data spans point into `bytes`, which must outlive `out`. Bounds-checked:
/// a truncated or malformed file fails with a message, never reads past the end.
bool ParseGguf(std::span<const std::uint8_t> bytes, GgufFile& out, std::string* error = nullptr);

/// Writes a GGUF v3 file (metadata + tensors with their bytes): tools, tests and quantised exports.
struct GgufWriteTensor { std::string name; std::vector<std::uint64_t> dims; GgmlType type; std::span<const std::uint8_t> data; };
std::vector<std::uint8_t> WriteGguf(const std::vector<std::pair<std::string, GgufValue>>& metadata, std::span<const GgufWriteTensor> tensors,
                                    std::uint32_t alignment = 32);

} // namespace macro
