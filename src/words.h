#pragma once
// Words as a picture, to put on another.

#include "edit.h"

#include <string>

namespace picture {

// `size` pixels high letters, as wide as they need. Nothing, if there's nothing to see.
[[nodiscard]] Image words(const std::string& utf8, double size, uint32_t colour);

}  // namespace picture
