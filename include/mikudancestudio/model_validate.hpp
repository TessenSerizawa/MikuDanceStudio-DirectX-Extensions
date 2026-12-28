// Structural check of a PMX / PMD file before the loader touches it.
//
// The loaders are faithful ports: they trust every count, length and index in
// the file, so a truncated or corrupted model takes the whole program down.
// This pass walks the same layout the loaders read and reports the first value
// they could not survive. It changes nothing and needs no Windows headers.
#pragma once

#include <cstddef>
#include <cstdint>

namespace mikudancestudio {

struct ModelDataProblem {
    const wchar_t* section = L""; // e.g. L"face" (English)
    const wchar_t* sectionJa = L"";
    const wchar_t* reason = L"";
    const wchar_t* reasonJa = L"";
    std::int64_t index = -1;      // element inside the section, -1 = the count itself
    std::size_t offset = 0;       // byte offset where it was detected
};

// True when the loader can read `data` safely. A file that is neither PMX nor
// PMD, or a PMX with a version / text encoding the loader rejects itself, is
// also "true": the loader has its own message for those.
bool ValidateModelData(const std::uint8_t* data, std::size_t size, ModelDataProblem* problem);

} // namespace mikudancestudio
