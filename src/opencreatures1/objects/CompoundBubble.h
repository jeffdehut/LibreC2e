#pragma once

#include "CompoundObject.h"
#include "ImageGallery.h"

#include <array>
#include <stdint.h>
#include <string>

// Creatures 2's message panels (`new: cbub`, C2-CMD-047): a compound object with up to ten text
// parts, each filled from the game's string table or by a script. The string number given when
// it's made is the first of its strings; `bbtx` picks one counting from there.
struct CompoundBubble : CompoundObject {
	struct Text {
		bool used = false;
		int32_t x = 0, y = 0, width = 0;
		std::string text;
	};
	int32_t first_string = 0;
	std::array<Text, 10> texts;
	ImageGallery charset;

	void render(class RenderSystem&) const override;
};
