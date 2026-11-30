/* SPDX-License-Identifier: MIT */
/*
 * Stardust: the application thread describes a tree of nodes; the render
 * core owns a mirror of it on its own thread and does layout, implicit
 * animation, touch handling and drawing. The two sides only exchange
 * mutations and events, so a busy application never stalls an animation,
 * the way Cascades worked on BlackBerry 10.
 */
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

namespace stardust {

using NodeId = uint32_t;

enum class Kind : uint8_t { Container, Label, Plot, Image };
enum class Layout : uint8_t { Stack, Dock };
enum class Orientation : uint8_t { TopToBottom, LeftToRight };
enum class Align : uint8_t { Fill, Start, Center, End };

struct Color {
	float r = 0, g = 0, b = 0, a = 0;
	static Color rgb(uint32_t argb) {
		return {((argb >> 16) & 0xff) / 255.0f, ((argb >> 8) & 0xff) / 255.0f,
			(argb & 0xff) / 255.0f, ((argb >> 24) & 0xff) / 255.0f};
	}
};

enum class Prop : uint8_t {
	Background, Radius, Opacity, Scale, TranslationX, TranslationY,
	Text, TextColor, FontSize, Bold, Points,
	Layout, Orientation, Spacing, Padding,
	PreferredWidth, PreferredHeight, HorizontalAlign, VerticalAlign,
	Animated, // 0: changes apply at once
	Duration, // implicit animation length, ms (default 250)
	// Materials: a vertical gradient from Background to BackgroundEnd (when
	// that is not transparent), then the effects below, all in logical px.
	BackgroundEnd, Gloss, BorderWidth, BorderColor, Bevel, InnerShadow,
	Shadow, ShadowColor, Glow, InnerGlow, GlowColor, Material,
	TextShadowColor, TextShadowOffset, TextGlow, TextGlowColor,
	LightAngle, // degrees; on the root node, lights every chrome surface
	// Focus, for remote controls and keyboards. A focusable node takes part in
	// directional navigation; while focused it lifts by FocusScale, gains
	// FocusShadow (logical px of blur) and a FocusHighlight sheen (0..1), and
	// leans FocusTilt px towards the direction focus arrived from.
	Focusable, FocusScale, FocusShadow, FocusHighlight, FocusTilt,
	Focus, // any value: move the focus to this node
	Scroll, // ScrollAxis: keeps the focused descendant inside the node
	// Images: a PNG or JPEG file, decoded off the render thread; FillMode
	// says how it meets the node's box. Its pixel size is the natural size.
	Source, // std::string: a local file path
	FillMode, // FillMode
};

enum class FillMode : uint8_t { Fit, Crop, Stretch };

enum class ScrollAxis : uint8_t { None, Horizontal, Vertical };

enum class Surface : uint8_t { Plain, Brushed, Chrome };

using Value = std::variant<float, Color, std::string, int, std::vector<float>>;

struct Mutation {
	enum Op : uint8_t { Create, Destroy, Append, Set } op;
	NodeId node = 0;
	NodeId parent = 0; // Append
	Kind kind = Kind::Container; // Create
	Prop prop = Prop::Opacity; // Set
	Value value;
};

struct Event {
	enum Type : uint8_t {
		Pressed, Released, Clicked, Closed,
		Focused, Unfocused, // node gained or lost the focus
		Activated, // OK on the focused node
		Back, // Back or Escape; node is the focused node, or 0
		Key, // any other key, or an arrow with nowhere to go: key and down
		ImageStatus, // an Image's source loaded (key 1) or failed (key 2); x, y: its size
	} type;
	NodeId node = 0;
	float x = 0, y = 0;
	uint32_t key = 0; // Linux evdev code
	bool down = false;
};

/* The only state shared between the application and render threads. */
class Bridge {
public:
	void post(Mutation mutation);
	void post(std::vector<Mutation> mutations);
	std::vector<Mutation> take_mutations();

	void push_event(Event event);
	std::vector<Event> take_events();
	/* Blocks the application thread until an event or the timeout. */
	std::vector<Event> wait_events(int timeout_ms);

	std::function<void()> wake_core; // set by the render core
	/* Called on the render thread after each event, for event loops that
	 * cannot block in wait_events (the QML front end). */
	std::function<void()> on_event;

private:
	std::mutex mutex_;
	std::vector<Mutation> mutations_;
	std::vector<Event> events_;
	std::condition_variable event_ready_;
};

} // namespace stardust
