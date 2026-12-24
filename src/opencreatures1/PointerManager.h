#pragma once

#include <vector>

#include "objects/ObjectHandle.h"

#include <stdint.h>

class Object;
// Intentional native hit testing: controls, enclosed objects, then drawing plane.
Object* find_object_under_pointer(float worldx, float worldy, uint8_t required_attr);

struct BackendEvent;

class PointerManager {
  public:
	ObjectHandle m_pointer_tool;
	// After a world loads: whatever the hand held when it was saved is held again (only the
	// object's side is saved). Only one thing fits; anything else is let go.
	void restore_hold();
	// object attached to the pointer by EDIT, e.g. a newly injected object being placed
	ObjectHandle m_edited_object;
	// object picked up with a right-click, held at the offset it was grabbed at
	ObjectHandle m_carried_object;
	float m_carried_offset_x = 0;
	float m_carried_offset_y = 0;

	void update_hand_pose(Object& hand);
	bool m_was_holding = false;
	ObjectHandle m_last_held;

	void pick_up(ObjectHandle object, float object_x, float object_y);
	// A script took what the hand holds (MCRT, SLIM): the hand lets go of it without a drop,
	// as KILL makes it, and it is drawn on its own plane again. Not in the original, where the
	// hand froze (LibreCreatures, original-bugs.md row 111). Nothing happens if the hand
	// doesn't hold it.
	void let_go_without_drop(Object& object);

	// The hand's own animation scripts (events 50-54: activate 1, activate 2, deactivate,
	// pick up, let go) run on the hand, using the script under the target's classifier if
	// there is one, otherwise the hand's own (batch 4, Q6-Q8).
	void run_hand_script(Object* target, int32_t event);

	// The editing option (batch 2, Q12; batch 3, Q2): the hand can pick up creatures, and
	// Shift + left-click grabs any object to drag it freely. The interface sets shift_down.
	bool m_editing = false;
	bool m_shift_down = false;
	bool m_push_hand = false; // Creatures 2: a click shoves a creature instead of teaching it
	// set while m_edited_object was grabbed with Shift (it stays where it's let go)
	bool m_edit_free = false;
	// set while the mouse is over the interface rather than the world
	bool m_over_interface = false;
	// set during a strict or relaxed wolfling run: the hand can't touch the world
	bool m_locked = false;

	float m_screenx;
	float m_screeny;

	PointerManager() {}
	// The hand's throw (C2-UI-112): the original takes the mouse's movement between its last two
	// move messages, at most 50 either way. A modern mouse sends hundreds a second, a pixel or two
	// apart, so here it is the hand's speed over the last tick (90 ms), in pixels per tick.
	struct HandSample { double time; float x, y; };
	std::vector<HandSample> m_hand_samples;
	float m_move_dx = 0, m_move_dy = 0; // set by a test instead of the samples when not 0
	bool m_have_move = false;
	void throw_speed(int32_t& vx, int32_t& vy) const;

	void update();
	void handle_event(const BackendEvent& event);
};