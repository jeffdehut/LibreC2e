#include "ImageManager.h"

#include "EngineContext.h"
#include "GameVersion.h"
#include "PathManager.h"
#include "common/Ascii.h"
#include "common/Exception.h"
#include "common/NumericCast.h"
#include "common/backend/Backend.h"
#include "common/io/FileReader.h"
#include "common/io/FileWriter.h"
#include "common/io/SpanReader.h"
#include "../../third_party/librecreatures/C1ArtRepairs.h"
#include "fileformats/ImageUtils.h"
#include "fileformats/paletteFile.h"
#include "fileformats/s16Image.h"
#include "fileformats/sprImage.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <fmt/core.h>

namespace fs = std::filesystem;


ImageManager::ImageManager() {
}

static ImageGallery build_gallery(const std::string& name, int32_t absolute_base, const std::vector<int32_t>& offsets, const MultiImage& images) {
	// stupid simple atlas-ing, can make this better

	// The frames side by side in one row; or, when that row would be wider than textures can
	// be (some Creatures 2 sprite files), in rows of at most kMaxRow
	constexpr int32_t kMaxRow = 8192;
	int32_t total_width = 0;
	int32_t max_height = 0;
	for (const auto& img : images) {
		total_width += img.width;
		if (img.height > max_height) {
			max_height = img.height;
		}
	}
	std::vector<Rect2i> locations;
	int32_t texture_width = total_width, texture_height = max_height;
	if (total_width <= 2 * kMaxRow) {
		int32_t x = 0;
		for (const auto& img : images) {
			locations.push_back(Rect2i{x, 0, img.width, img.height});
			x += img.width;
		}
	} else {
		int32_t x = 0, y = 0, row_height = 0;
		texture_width = 0;
		for (const auto& img : images) {
			if (x > 0 && x + img.width > kMaxRow) {
				x = 0;
				y += row_height;
				row_height = 0;
			}
			locations.push_back(Rect2i{x, y, img.width, img.height});
			x += img.width;
			row_height = std::max(row_height, img.height);
			texture_width = std::max(texture_width, x);
		}
		texture_height = y + row_height;
	}

	ImageGallery gallery;
	gallery.name = name;
	gallery.absolute_base = absolute_base;
	gallery.offsets = offsets;
	gallery.texture = get_backend()->createTexture(texture_width, texture_height);

	for (size_t index = 0; index < images.size(); ++index) {
		const auto& img = images[index];
		const Rect2i location = locations[index];
		gallery.texture_locations.push_back(location);
		// the visible part: pixels that aren't palette entry 0, the see-through colour
		Rect2i bounds{0, 0, img.width, img.height};
		if (img.format == if_index8 && img.width > 0 && img.height > 0) {
			int32_t left = img.width, top = img.height, right = -1, bottom = -1;
			for (int32_t y = 0; y < img.height; ++y) {
				for (int32_t x = 0; x < img.width; ++x) {
					if (img.data[static_cast<size_t>(y * img.width + x)] != 0) {
						left = std::min(left, x);
						right = std::max(right, x);
						top = std::min(top, y);
						bottom = std::max(bottom, y);
					}
				}
			}
			if (right >= left) {
				bounds = Rect2i{left, top, right - left + 1, bottom - top + 1};
			}
		}
		gallery.content_bounds.push_back(bounds);
		if (img.width > 0 && img.height > 0) {
			// Creatures 1 has a few sprites with 0x0 size at end of files
			get_backend()->updateTexture(gallery.texture, location, img);
		}
	}
	gallery.source = std::make_shared<const MultiImage>(images);
	return gallery;
}

ImageGallery make_gallery(const std::string& name, int32_t absolute_base, const std::vector<int32_t>& offsets, const MultiImage& images) {
	return build_gallery(name, absolute_base, offsets, images);
}

void ImageManager::load_default_palette() {
	if (is_c2()) {
		return; // Creatures 2's sprites are 16-bit colour, with no palette
	}
	auto palette_dta_path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, "PALETTE.DTA");
	if (palette_dta_path.empty()) {
		throw Exception("Couldn't find PALETTE.DTA");
	}
	m_default_palette = ReadPaletteFile(palette_dta_path);
}

const ImageGallery& ImageManager::get_image(std::string name, int32_t absolute_base, int32_t image_count, ImageType allowed_types) {
	if (image_count <= 0) {
		throw Exception(fmt::format("ImageManager::get_image called with image_count=0 (name={:?})", name));
	}

	name = to_ascii_lowercase(name);

	// do we have it loaded already?
	ImageGalleryKey key{name, absolute_base, image_count};
	auto it = m_cache.find(key);
	if (it != m_cache.end()) {
		return it->second;
	}

	// nope, load it
	GalleryOrigin origin;
	origin.files = {name};
	origin.absolute_base = absolute_base;
	origin.image_count = image_count;
	origin.background = (allowed_types & IMAGE_IS_BACKGROUND) != 0;
	if (!(allowed_types & IMAGE_SPR)) {
		throw Exception(fmt::format("Couldn't find image {:?}", name));
	}
	std::vector<int32_t> offsets;
	auto images = load_images(origin, offsets);
	m_cache[key] = build_gallery(name, absolute_base, offsets, images);
	m_cache[key].origin = std::make_shared<const GalleryOrigin>(std::move(origin));
	return m_cache[key];
}

// a Creatures 1 head part's sprite file: "a", then the sex and age digit, then two for the breed
static bool is_head_part_file(const std::string& name) {
	return name.size() == 4 && (name[0] == 'a' || name[0] == 'A') &&
		std::all_of(name.begin() + 1, name.end(), [](char c) { return c >= '0' && c <= '9'; });
}

MultiImage ImageManager::load_images(const GalleryOrigin& origin, std::vector<int32_t>& offsets) {
	MultiImage images;
	offsets.clear();
	if (origin.image_count > 0) {
		// part of one file
		const std::string name = origin.files.empty() ? std::string() : origin.files.front();
		if (is_c2()) {
			// Creatures 2's 16-bit sprite files (C2-SFC-031): the gallery's frames from the first
			auto path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, name + ".s16");
			if (path.empty()) {
				throw Exception(fmt::format("Couldn't find image {:?}", name));
			}
			FileReader in(path);
			MultiImage all = ReadS16File(in);
			if (origin.absolute_base < 0 || static_cast<size_t>(origin.absolute_base) > all.size() || (origin.background && static_cast<size_t>(origin.absolute_base + origin.image_count) > all.size())) {
				throw Exception(fmt::format("Image {:?} has {} frames, not {} from {}", name, all.size(), origin.image_count, origin.absolute_base));
			}
			// C2-FIX-272: a range longer than the file is accepted, clamped to the file, and
			// every number past the file's last image is a blank one (logged once per file)
			const auto available = std::min(all.size() - static_cast<size_t>(origin.absolute_base), static_cast<size_t>(origin.image_count));
			MultiImage part(all.begin() + origin.absolute_base, all.begin() + origin.absolute_base + static_cast<ptrdiff_t>(available));
			if (available < static_cast<size_t>(origin.image_count)) {
				static std::set<std::string> told;
				if (told.insert(name).second) {
					fmt::print("WARNING: image file {:?} has {} images; the range {} from {} is clamped, the rest are blank\n", name, all.size(), origin.image_count, origin.absolute_base);
				}
				Image blank;
				blank.width = blank.height = 1;
				blank.format = all.empty() ? if_rgb555 : all.front().format;
				blank.colorkey = Color{0, 0, 0, 255};
				blank.data = shared_array<uint8_t>(2);
				blank.data[0] = blank.data[1] = 0;
				part.resize(static_cast<size_t>(origin.image_count), blank);
			}
			if (origin.background) {
				part = {ImageUtils::StitchBackground(part)};
			}
			offsets.assign(part.size(), 0);
			return part;
		}
		auto path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, name + ".spr");
		if (path.empty()) {
			throw Exception(fmt::format("Couldn't find image {:?}", name));
		}
		// TODO: faster to memory map file?
		SprFileData data;
		if (openc1::librecreatures::is_spinning_top_file(name)) {
			// Not in the original: the spinning top's pictures, redrawn with even pixels in
			// memory when the file is exactly the shipped one (LibreCreatures, original-bugs.md
			// row 107). The file itself isn't changed.
			std::ifstream file(path, std::ios::binary);
			std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
			openc1::librecreatures::repair_spinning_top(bytes);
			SpanReader in(std::span<const uint8_t>(bytes.data(), bytes.size()));
			data = ReadSprFileWithMetadata(in, origin.absolute_base, origin.image_count);
		} else {
			FileReader in(path);
			data = ReadSprFileWithMetadata(in, origin.absolute_base, origin.image_count);
		}
		for (auto& i : data.images) {
			if (i.format == if_index8 && !i.palette) {
				i.palette = m_default_palette;
			}
		}
		if (origin.background) {
			// ugly, stitch directly into a Texture?
			data.images = {ImageUtils::StitchBackground(data.images)};
		}
		offsets = data.offsets;
		return data.images;
	}
	for (const auto& source : origin.files) {
		auto path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, source + ".spr");
		if (path.empty()) {
			throw Exception(fmt::format("Couldn't find image {:?}", source));
		}
		FileReader in(path);
		MultiImage frames = ReadSprFile(in);
		if (is_head_part_file(source)) {
			// Not in the original, which never shows the angry face: a head file that paints the
			// angry frames' background opaque black (the stock A020.spr) has it cleared, before
			// the creature's colours (LibreCreatures, original-bugs.md row 88; issue #23 there)
			for (const int frame : openc1::librecreatures::ANGRY_HEAD_FRAMES) {
				if (static_cast<size_t>(frame) < frames.size() && frames[static_cast<size_t>(frame)].format == if_index8) {
					auto& img = frames[static_cast<size_t>(frame)];
					openc1::librecreatures::clear_opaque_black_background(img.data.data(), img.width, img.height);
				}
			}
		}
		for (auto& img : frames) {
			if (origin.remapped) {
				for (size_t pixel = 0; pixel < img.data.size(); ++pixel) img.data[pixel] = origin.remap[img.data[pixel]];
			}
			img.palette = m_default_palette;
			images.push_back(img);
		}
	}
	// header offsets as the original engine writes them: data directly after the header
	int32_t offset = numeric_cast<int32_t>(2 + 8 * images.size());
	for (const auto& img : images) {
		offsets.push_back(offset);
		offset += img.width * img.height;
	}
	return images;
}

void ImageManager::forget(const std::string& name) {
	const auto lower = to_ascii_lowercase(name);
	std::erase_if(m_cache, [&](const auto& entry) { return to_ascii_lowercase(entry.first.name) == lower; });
}

bool ImageManager::has_spr_image(const std::string& name) {
	return !g_engine_context.paths->find_path(PATH_TYPE_IMAGE, to_ascii_lowercase(name) + ".spr").empty();
}

void ImageManager::add_joined_spr_image(std::string name, const std::vector<std::string>& sources, const std::string& file_name, const std::array<uint8_t, 256>* palette_remap) {
	name = to_ascii_lowercase(name);

	GalleryOrigin origin;
	origin.files = sources;
	if (palette_remap) {
		origin.remapped = true;
		origin.remap = *palette_remap;
	}
	std::vector<int32_t> offsets;
	MultiImage images = load_images(origin, offsets);

	ImageGalleryKey key{name, 0, numeric_cast<int32_t>(images.size())};
	m_cache[key] = build_gallery(name, 0, offsets, images);
	m_cache[key].origin = std::make_shared<const GalleryOrigin>(std::move(origin));

	if (!file_name.empty()) {
		auto out = g_engine_context.paths->create_file(PATH_TYPE_IMAGE, file_name + ".spr");
		// F083: canonical offsets point to the actual first image byte. The reader
        // still accepts the historical two-byte C1 gap in original sprite files.
        WriteSprFile(out, images, false);
		out.close();
	}
}

std::vector<int32_t> ImageManager::add_joined_s16(const std::string& name, const std::vector<std::string>& sources, const std::function<uint16_t(uint16_t, bool)>& change) {
	MultiImage images;
	std::vector<int32_t> bases;
	for (const auto& source : sources) {
		bases.push_back(numeric_cast<int32_t>(images.size()));
		const auto path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, source + ".s16");
		if (path.empty()) {
			throw Exception(fmt::format("Couldn't find image {:?}", source));
		}
		FileReader in(path);
		for (auto& image : ReadS16File(in)) {
			const bool rgb565 = image.format == if_rgb565;
			auto* pixels = reinterpret_cast<uint16_t*>(image.data.data());
			for (size_t i = 0; i < image.data.size() / 2; ++i) {
				pixels[i] = change(pixels[i], rgb565);
			}
			images.push_back(std::move(image));
		}
	}
	bases.push_back(numeric_cast<int32_t>(images.size()));
	const auto lower = to_ascii_lowercase(name);
	ImageGalleryKey key{lower, 0, numeric_cast<int32_t>(images.size())};
	m_cache[key] = build_gallery(lower, 0, std::vector<int32_t>(images.size(), 0), images);
	return bases;
}

ImageGallery ImageManager::get_charset_rgb(uint32_t background, uint32_t text, uint32_t alias) {
	const auto rgb = [](uint32_t c) {
		Color out{};
		out.r = static_cast<uint8_t>(c >> 16);
		out.g = static_cast<uint8_t>(c >> 8);
		out.b = static_cast<uint8_t>(c);
		out.a = 255;
		return out;
	};
	const auto saved = m_default_palette;
	m_default_palette = shared_array<Color>(256);
	m_default_palette[1] = rgb(background);
	m_default_palette[2] = rgb(text);
	m_default_palette[3] = rgb(alias);
	auto gallery = get_charset_dta(background ? 1 : 0, 2, 3);
	m_default_palette = saved;
	return gallery;
}

ImageGallery ImageManager::get_charset_dta(uint32_t bgcolor, uint32_t textcolor, uint32_t aliascolor) {
	// TODO: cache this?

	fs::path path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, "charset.dta");
	if (path.empty()) {
		throw Exception("Couldn't find charset.dta");
	}

	auto images = ImageUtils::ReadImage(path);
	size_t character = 0;
	for (auto& i : images) {
		if (i.format != if_index8) {
			throw Exception("Expected charset.dta to have format if_index8");
		}
		i.palette = m_default_palette;
		// C2-FIX-308: Creatures 2's font has control characters 0, 8, 9 and 10 filled with a value
		// that means no colour; draw them as nothing. (Other values above 2 are the second colour, below.)
		if (is_c2() && (character == 0 || (character >= 8 && character <= 10))) {
			std::fill(i.data.begin(), i.data.end(), uint8_t{0}); // 0 becomes the background below
		}
		++character;
		for (ptrdiff_t j = 0; j < numeric_cast<ptrdiff_t>(i.data.size()); ++j) {
			if (i.data[j] == 0) {
				i.data[j] = numeric_cast<uint8_t>(bgcolor);
			} else if (i.data[j] == 1) {
				i.data[j] = numeric_cast<uint8_t>(textcolor);
			} else if (i.data[j] > 1) {
				// Creatures 1 has some character pixels > 2 that just read colors
				// randomly from memory. Don't do that, just give them the aliascolor.
				i.data[j] = numeric_cast<uint8_t>(aliascolor);
			}
		}
	}

	return build_gallery("charset.dta", 0, std::vector<int32_t>{}, images);
}