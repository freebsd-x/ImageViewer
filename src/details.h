#pragma once
// What a picture's file says of it: the camera, the date, its colours. And what of that
// goes into a file saved from it.

#include <cstdint>
#include <string>
#include <string_view>

namespace picture {

struct Details {
    uint32_t w = 0, h = 0;
    std::string make, model, taken, exposure, aperture, iso, length;
};

[[nodiscard]] Details detailsOf(std::string_view file);

// The photo's Exif data ("Exif\0\0…"), for a file whose pixels are already upright: it says
// so, and the small picture in it, which isn't this one any more, is left out. From a JPEG.
[[nodiscard]] std::string exifToKeep(std::string_view file);
// The description of its colours (an ICC profile); nothing: the usual ones. JPEG and PNG.
[[nodiscard]] std::string coloursOf(std::string_view file);

// Put into a JPEG, or a PNG, just made.
[[nodiscard]] std::string withKept(std::string made, const std::string& exif, const std::string& colours);

}  // namespace picture
