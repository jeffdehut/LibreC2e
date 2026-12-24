#pragma once

#include "common/Color.h"
#include "common/shared_array.h"
#include "opencreatures1/ImageGallery.h"

#include <functional>
#include <array>
#include <map>
#include <stdint.h>
#include <string>
#include <vector>


// a gallery made from pictures already loaded (a recording's sprites)
ImageGallery make_gallery(const std::string& name, int32_t absolute_base, const std::vector<int32_t>& offsets, const MultiImage& images);

class ImageManager {
  public:
	enum ImageType {
		IMAGE_IS_BACKGROUND = 1,
		IMAGE_SPR = 2,
	};

	ImageManager();
	void load_default_palette();
	const shared_array<Color>& default_palette() const { return m_default_palette; }
	const ImageGallery& get_image(std::string name, int32_t absolute_base, int32_t image_count, ImageType allowed_types);
	bool has_spr_image(const std::string& name);
	// Makes `name` available to get_image() as the given sprite files joined end to end,
	// the way Creatures 1 builds a creature's sprite file from its body parts.
	// Joins sprite files into one gallery called name. If file_name isn't empty, the joined
	// images are also written to Images/<file_name>.spr in the layout the original uses for
	// creatures' sprite files.
	void add_joined_spr_image(std::string name, const std::vector<std::string>& sources, const std::string& file_name = "", const std::array<uint8_t, 256>* palette_remap = nullptr);
	ImageGallery get_charset_dta(uint32_t bgcolor, uint32_t textcolor, uint32_t aliascolor);
	// A Creatures 2 creature's pictures: the parts' .s16 files in order, every pixel changed by
	// `change` (the pixel, and whether it's 5-6-5), under the given name. Returns where each
	// part starts, and the total at the end.
	// Lets go of what's kept under a name, once nothing shows it
	void forget(const std::string& name);
	std::vector<int32_t> add_joined_s16(const std::string& name, const std::vector<std::string>& sources, const std::function<uint16_t(uint16_t, bool)>& change);
	// Creatures 2 has no palette: the colours are 0xRRGGBB, and 0 for the background is
	// see-through
	ImageGallery get_charset_rgb(uint32_t background, uint32_t text, uint32_t alias);
	// The pictures (and their offsets in the file) for a gallery from sprite files, exactly as
	// get_image() and add_joined_spr_image() make them. Throws if a file is missing.
	MultiImage load_images(const GalleryOrigin& origin, std::vector<int32_t>& offsets);

  private:
	struct ImageGalleryKey {
		std::string name;
		int32_t absolute_base;
		int32_t image_count;

		bool operator<(const ImageGalleryKey& other) const {
			// stupid std::map and STL
			if (name != other.name)
				return name < other.name;
			if (absolute_base != other.absolute_base)
				return absolute_base < other.absolute_base;
			return image_count < other.image_count;
		}
	};
	std::map<ImageGalleryKey, ImageGallery> m_cache;
	shared_array<Color> m_default_palette;
};