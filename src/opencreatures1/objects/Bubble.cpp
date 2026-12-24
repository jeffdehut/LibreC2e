#include "Recording.h"
#include "Bubble.h"

#include "ImageManager.h"
#include "HdArt.h"
#include "common/render/RenderItem.h"
#include "common/render/RenderSystem.h"

#include "EngineContext.h"
#include "objects/Bubble.h"
#include "GameVersion.h"
#include "ObjectManager.h"
#include "SFCSerialization.h"
#include "fileformats/sfc/Bubble.h"

void Bubble::serialize(SFCContext& ctx, sfc::BubbleV1* bub) {
	SimpleObject::serialize(ctx, bub);
	if (ctx.is_storing()) {
		bub->life = life;
		bub->creator = ctx.dump_object(g_engine_context.objects->try_get(creator)).get();
		bub->text = text;
	} else {
		life = bub->life;
		creator = ctx.load_object(bub->creator);
		text = bub->text;
	}
}

void Bubble::bubble_tick() {
	if (life > 0 && --life == 0) {
		g_engine_context.objects->destroy_later(uid);
	}
	// follow the speaker
	if (auto* speaker = g_engine_context.objects->try_get(creator)) {
		auto at = speaker->get_bbox();
		if (!has_offset) {
			auto here = get_bbox();
			offset_x = here.x - at.x;
			offset_y = here.y - at.y;
			has_offset = true;
		}
		set_position(at.x + offset_x, at.y + offset_y);
	}
}

void Bubble::render(RenderSystem& rendersystem) const {
	// Keep each backdrop and its letters together above world scenery, including
	// loaded bubbles whose saved part plane differs from the object's plane.
	const int32_t plane = 1000000000 + static_cast<int32_t>(uid.index) * 2;
	if (is_c2()) {
		render_c2(rendersystem, plane);
		return;
	}
	if (part.gallery().has_frame(part.frame())) {
		if (Recording::g_capturing) Recording::note(part.gallery(), part.frame(), part.x(), part.y(), plane, 2);
		auto background = HdArt::render_item(part.gallery(), part.frame(), part.x(), part.y(), plane);
		background.layer = 2;
		rendersystem.add(background);
	}
	// Batch 4, Q18: one line in the game's font (CHARSET.DTA: 0 is colour 242, 1 is colour 11,
	// 2 is colour 194), centred on the band from (6, 3) to (150, 15): x = 6 + (144 - width) / 2,
	// y = 3. Characters are spaced by their width + 1.
	static ImageGallery charset;
	static uint64_t generation = 0;
	if (generation != g_engine_context.generation()) { charset = {}; generation = g_engine_context.generation(); }
	if (!charset) {
		charset = is_c2() ? g_engine_context.images->get_charset_rgb(0, 0x202020, 0x808080) : g_engine_context.images->get_charset_dta(242, 11, 194);
	}
	auto glyph = [&](char ch) { const auto frame = static_cast<unsigned char>(ch); return charset.has_frame(frame) ? frame : static_cast<unsigned char>('?'); };
	float width = 0;
	for (char ch : text) {
		width += numeric_cast<float>(charset.width(glyph(ch)) + 1);
	}
	auto bbox = get_bbox();
	float x = bbox.x + 6 + (144 - width) / 2;
	const float y = bbox.y + 3;
	for (char ch : text) {
		const auto frame = glyph(ch);
		if (Recording::g_capturing) {
			Recording::note(charset, frame, x, y, plane + 1, 2);
		}
		auto letter = create_render_item_texture(charset.texture, charset.texture_locations[frame], x, y, plane + 1);
		letter.layer = 2;
		rendersystem.add(letter);
		x += numeric_cast<float>(charset.width(frame) + 1);
	}
}

// Creatures 2's bubble (C2-REND-062): a pale rectangle 16, 26 or 36 characters wide, written in
// at 6 pixels a character
void Bubble::render_c2(RenderSystem& rendersystem, int32_t plane) const {
	static ImageGallery charset;
	static uint64_t generation = 0;
	if (generation != g_engine_context.generation()) {
		charset = {};
		generation = g_engine_context.generation();
	}
	if (!charset) {
		charset = g_engine_context.images->get_charset_rgb(0, 0x202020, 0x808080);
	}
	const size_t columns = text.size() <= 16 ? 16 : text.size() <= 26 ? 26 : 36;
	const float width = static_cast<float>(columns * 6 + 10), height = 18;
	const float left = static_cast<float>(part.x()), top = static_cast<float>(part.y());
	// filled a row at a time (the renderer's rectangles are outlines), then edged
	for (float row = 1; row < height - 1; ++row) {
		auto line = create_render_item_line(left + 1, left + width - 1, top + row, top + row, Color{198, 255, 255, 255});
		line.z = plane;
		line.layer = 2;
		rendersystem.add(line);
	}
	auto edge = create_render_item_rect(Rect2f{left, top, width, height}, Color{140, 138, 148, 255});
	edge.z = plane;
	edge.layer = 2;
	rendersystem.add(edge);
	float x = left + 5 + static_cast<float>(columns * 6 - text.size() * 6) / 2;
	for (const char ch : text) {
		const auto frame = static_cast<unsigned char>(ch);
		if (charset.has_frame(frame)) {
			auto letter = create_render_item_texture(charset.texture, charset.texture_locations[frame], x, top + 3, plane + 1);
			letter.layer = 2;
			rendersystem.add(letter);
		}
		x += 6;
	}
}
