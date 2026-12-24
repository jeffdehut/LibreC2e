#include "CompoundBubble.h"

#include "common/NumericCast.h"
#include "common/render/RenderSystem.h"

#include <string_view>

void CompoundBubble::render(RenderSystem& rendersystem) const {
	Object::render(rendersystem);
	if (!charset) {
		return;
	}
	auto width_of = [&](std::string_view s) {
		int32_t w = 0;
		for (char c : s) {
			const auto frame = static_cast<unsigned char>(c);
			w += charset.has_frame(frame) ? charset.width(frame) + 1 : 0;
		}
		return w;
	};
	const auto box = get_bbox();
	const int32_t z = get_z_order() + 100;
	for (const auto& t : texts) {
		if (!t.used) {
			continue;
		}
		// whole words, as many to a line as fit the part's width
		float y = box.y + static_cast<float>(t.y);
		size_t pos = 0;
		while (pos < t.text.size()) {
			size_t end = pos, fits = pos;
			while (end < t.text.size()) {
				size_t next = t.text.find(' ', end + 1);
				next = next == std::string::npos ? t.text.size() : next;
				if (end > pos && width_of(std::string_view(t.text).substr(pos, next - pos)) > t.width) {
					break;
				}
				end = fits = next;
			}
			float x = box.x + static_cast<float>(t.x);
			for (size_t i = pos; i < fits; ++i) {
				const auto frame = static_cast<unsigned char>(t.text[i]);
				if (charset.has_frame(frame)) {
					rendersystem.add(create_render_item_texture(charset.texture, charset.texture_locations[frame], x, y, z));
					x += numeric_cast<float>(charset.width(frame) + 1);
				}
			}
			y += numeric_cast<float>(charset.height('A') + 2);
			pos = fits;
			while (pos < t.text.size() && t.text[pos] == ' ') {
				pos++;
			}
		}
	}
}
