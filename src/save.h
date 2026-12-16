#pragma once
// A picture made into a file.

#include "edit.h"

#include <string>
#include <string_view>

namespace picture {

enum class Format { None, Jpeg, Png, WebP };
// By the end of its name.
[[nodiscard]] Format formatOf(std::string_view name) noexcept;

// Nothing, and why in `error`, if it can't. (A JPEG has no clear parts: they're white.)
[[nodiscard]] std::string encoded(const Image& image, Format format, std::string& error);

}  // namespace picture
