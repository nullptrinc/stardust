/* SPDX-License-Identifier: MIT */
#include <EGL/egl.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <unordered_map>
#include <unordered_set>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include "core.h"
#include "images.h"
#include "renderer.h"
#include "tree.h"
#include "xdg-shell-client-protocol.h"

namespace stardust {

namespace {

constexpr int max_touch = 10;
constexpr float tap_slop = 12;
constexpr int max_focus_repeat = 10; // focus moves per second while an arrow is held

double now_seconds() {
	using clock = std::chrono::steady_clock;
	return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

} // namespace

struct Core::State {
	Bridge &bridge;
	CoreOptions options;
	std::atomic<bool> running{true};
	int wake_fd = -1;
	int interrupt_fd = -1;

	wl_display *display = nullptr;
	wl_compositor *compositor = nullptr;
	xdg_wm_base *wm_base = nullptr;
	wl_seat *seat = nullptr;
	wl_touch *touch = nullptr;
	wl_keyboard *keyboard = nullptr;
	wl_output *output = nullptr;
	wl_surface *surface = nullptr;
	xdg_surface *window = nullptr;
	xdg_toplevel *toplevel = nullptr;
	wl_egl_window *egl_window = nullptr;
	EGLDisplay egl_display = EGL_NO_DISPLAY;
	EGLContext egl_context = EGL_NO_CONTEXT;
	EGLSurface egl_surface = EGL_NO_SURFACE;

	int width = 360, height = 640, scale = 1;
	bool configured = false, resized = false, dirty = true;
	/* The next frame waits for this, in our own loop rather than inside
	 * eglSwapBuffers: a hidden window gets no frame callbacks, and a swap
	 * blocked on one would never see xdg_toplevel.close or the keys. */
	wl_callback *frame_callback = nullptr;

	/* STARDUST_TRACE: per-animation frame statistics on stderr. */
	bool trace = getenv("STARDUST_TRACE") != nullptr;
	bool tracing = false;
	double trace_start = 0, trace_last = 0, trace_max_gap = 0;
	int trace_frames = 0;
	const char *capture_path = getenv("STARDUST_CAPTURE");
	double capture_start = 0;

	Tree tree;
	Renderer renderer;

	/* Image files by path, shared by every Image that shows one, and
	 * dropped once none does. */
	struct Texture {
		enum State : uint8_t { Loading, Ready, Failed } state = Loading;
		GLuint id = 0;
		float width = 0, height = 0; // the file's pixel size
	};
	std::unordered_map<std::string, Texture> textures;
	std::unique_ptr<ImageLoader> loader;

	struct Touch {
		bool down = false;
		NodeId node = 0;
		float start_x = 0, start_y = 0, x = 0, y = 0;
	} touches[max_touch];

	/* Keys: arrows move the focus and repeat while held; OK activates. */
	uint32_t repeat_key = 0;
	double repeat_next = 0;
	int repeat_rate = 25, repeat_delay = 400; // the compositor's, from repeat_info
	NodeId ok_node = 0; // focused when OK went down

	State(Bridge &bridge, CoreOptions options) : bridge(bridge), options(std::move(options)) {}
	~State() { if (interrupt_fd >= 0) close(interrupt_fd); }

	bool connect();
	bool create_gl();
	void run();
	void draw(NodeId id, float alpha, float k, float tx, float ty);
	bool frame(); // true when the focus moved and wants another frame
	void teardown();

	/* Loads what Image nodes show, tells the application what came of it,
	 * and lets go of textures nobody shows. */
	void sync_images();
	void take_images();
	void draw_image(const Node &node, float x, float y, float k, float alpha);

	void key(uint32_t code, bool down);
	bool navigate(uint32_t code, double now);
	/* Tells the application about a focus change since `before`. */
	bool focus_events(NodeId before);
};

/* ---- Wayland listeners ---- */

static void wm_ping(void *, xdg_wm_base *base, uint32_t serial) {
	xdg_wm_base_pong(base, serial);
}
static const xdg_wm_base_listener wm_listener = {wm_ping};

static void window_configure(void *data, xdg_surface *window, uint32_t serial) {
	auto *s = static_cast<Core::State *>(data);
	xdg_surface_ack_configure(window, serial);
	s->configured = true;
	s->dirty = true;
}
static const xdg_surface_listener window_listener = {window_configure};

static void toplevel_configure(void *data, xdg_toplevel *, int32_t width, int32_t height,
		wl_array *) {
	auto *s = static_cast<Core::State *>(data);
	if (width > 0 && height > 0 && (width != s->width || height != s->height)) {
		s->width = width;
		s->height = height;
		s->resized = true;
	}
}
static void toplevel_close(void *data, xdg_toplevel *) {
	static_cast<Core::State *>(data)->bridge.push_event({Event::Closed});
}
static void toplevel_bounds(void *, xdg_toplevel *, int32_t, int32_t) {}
static void toplevel_capabilities(void *, xdg_toplevel *, wl_array *) {}
static void frame_done(void *data, wl_callback *callback, uint32_t) {
	wl_callback_destroy(callback);
	static_cast<Core::State *>(data)->frame_callback = nullptr;
}
static const wl_callback_listener frame_listener = {frame_done};

static const xdg_toplevel_listener toplevel_listener = {
	toplevel_configure, toplevel_close, toplevel_bounds, toplevel_capabilities,
};

static void output_geometry(void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t,
	const char *, const char *, int32_t) {}
static void output_mode(void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {}
static void output_done(void *, wl_output *) {}
static void output_scale(void *data, wl_output *, int32_t factor) {
	auto *s = static_cast<Core::State *>(data);
	if (factor != s->scale) {
		s->scale = factor;
		s->resized = true;
	}
}
static const wl_output_listener output_listener = {
	output_geometry, output_mode, output_done, output_scale,
};

static void touch_down(void *data, wl_touch *, uint32_t, uint32_t, wl_surface *, int32_t id,
		wl_fixed_t fx, wl_fixed_t fy) {
	auto *s = static_cast<Core::State *>(data);
	if (id < 0 || id >= max_touch) {
		return;
	}
	float x = wl_fixed_to_double(fx), y = wl_fixed_to_double(fy);
	NodeId node = s->tree.hit(x, y);
	s->touches[id] = {true, node, x, y, x, y};
	if (node) {
		s->bridge.push_event({Event::Pressed, node, x, y});
	}
}
static void touch_up(void *data, wl_touch *, uint32_t, uint32_t, int32_t id) {
	auto *s = static_cast<Core::State *>(data);
	if (id < 0 || id >= max_touch || !s->touches[id].down) {
		return;
	}
	auto &t = s->touches[id];
	t.down = false;
	if (!t.node) {
		return;
	}
	s->bridge.push_event({Event::Released, t.node, t.x, t.y});
	if (std::hypot(t.x - t.start_x, t.y - t.start_y) < tap_slop && s->tree.hit(t.x, t.y) == t.node) {
		s->bridge.push_event({Event::Clicked, t.node, t.x, t.y});
	}
}
static void touch_motion(void *data, wl_touch *, uint32_t, int32_t id, wl_fixed_t fx,
		wl_fixed_t fy) {
	auto *s = static_cast<Core::State *>(data);
	if (id >= 0 && id < max_touch && s->touches[id].down) {
		s->touches[id].x = wl_fixed_to_double(fx);
		s->touches[id].y = wl_fixed_to_double(fy);
	}
}
static void touch_frame(void *, wl_touch *) {}
static void touch_cancel(void *data, wl_touch *) {
	auto *s = static_cast<Core::State *>(data);
	for (auto &t : s->touches) {
		t.down = false;
	}
}
static const wl_touch_listener touch_listener = {
	touch_down, touch_up, touch_motion, touch_frame, touch_cancel,
};

/* Keys arrive as Linux evdev codes; no keymap is needed for navigation. */
static void keyboard_keymap(void *, wl_keyboard *, uint32_t, int32_t fd, uint32_t) {
	close(fd);
}
static void keyboard_enter(void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {}
static void keyboard_leave(void *data, wl_keyboard *, uint32_t, wl_surface *) {
	auto *s = static_cast<Core::State *>(data);
	s->repeat_key = 0;
	s->ok_node = 0;
}
static void keyboard_key(void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t key,
		uint32_t state) {
	static_cast<Core::State *>(data)->key(key, state == WL_KEYBOARD_KEY_STATE_PRESSED);
}
static void keyboard_modifiers(void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t,
	uint32_t) {}
static void keyboard_repeat_info(void *data, wl_keyboard *, int32_t rate, int32_t delay) {
	auto *s = static_cast<Core::State *>(data);
	s->repeat_rate = rate;
	s->repeat_delay = delay;
}
static const wl_keyboard_listener keyboard_listener = {
	keyboard_keymap, keyboard_enter, keyboard_leave, keyboard_key, keyboard_modifiers,
	keyboard_repeat_info,
};

static void seat_capabilities(void *data, wl_seat *seat, uint32_t caps) {
	auto *s = static_cast<Core::State *>(data);
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !s->touch) {
		s->touch = wl_seat_get_touch(seat);
		wl_touch_add_listener(s->touch, &touch_listener, s);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !s->keyboard) {
		s->keyboard = wl_seat_get_keyboard(seat);
		wl_keyboard_add_listener(s->keyboard, &keyboard_listener, s);
	}
}
static void seat_name(void *, wl_seat *, const char *) {}
static const wl_seat_listener seat_listener = {seat_capabilities, seat_name};

static void registry_global(void *data, wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	auto *s = static_cast<Core::State *>(data);
	if (!strcmp(interface, wl_compositor_interface.name)) {
		s->compositor = static_cast<wl_compositor *>(
			wl_registry_bind(registry, name, &wl_compositor_interface, 4));
	} else if (!strcmp(interface, xdg_wm_base_interface.name)) {
		s->wm_base = static_cast<xdg_wm_base *>(
			wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
		xdg_wm_base_add_listener(s->wm_base, &wm_listener, s);
	} else if (!strcmp(interface, wl_seat_interface.name) && !s->seat) {
		s->seat = static_cast<wl_seat *>(
			wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 5u)));
		wl_seat_add_listener(s->seat, &seat_listener, s);
	} else if (!strcmp(interface, wl_output_interface.name) && !s->output) {
		s->output = static_cast<wl_output *>(
			wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 2u)));
		wl_output_add_listener(s->output, &output_listener, s);
	}
}
static void registry_remove(void *, wl_registry *, uint32_t) {}
static const wl_registry_listener registry_listener = {registry_global, registry_remove};

/* ---- setup ---- */

bool Core::State::connect() {
	display = wl_display_connect(nullptr);
	if (!display) {
		fprintf(stderr, "stardust: cannot connect to the compositor\n");
		return false;
	}
	// Keep a private descriptor until after join: teardown may already have
	// disconnected Wayland when stop() runs. Never interrupt a reused fd.
	interrupt_fd = fcntl(wl_display_get_fd(display), F_DUPFD_CLOEXEC, 0);
	if (interrupt_fd < 0) return false;
	wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, this);
	wl_display_roundtrip(display);
	wl_display_roundtrip(display); // output scale, seat capabilities
	if (!compositor || !wm_base) {
		fprintf(stderr, "stardust: compositor lacks xdg-shell\n");
		return false;
	}
	surface = wl_compositor_create_surface(compositor);
	window = xdg_wm_base_get_xdg_surface(wm_base, surface);
	xdg_surface_add_listener(window, &window_listener, this);
	toplevel = xdg_surface_get_toplevel(window);
	xdg_toplevel_add_listener(toplevel, &toplevel_listener, this);
	xdg_toplevel_set_title(toplevel, options.title.c_str());
	xdg_toplevel_set_app_id(toplevel, options.app_id.c_str());
	wl_surface_commit(surface);
	while (!configured && wl_display_dispatch(display) >= 0) {
	}
	resized = false;
	return configured;
}

bool Core::State::create_gl() {
	egl_display = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(display));
	if (egl_display == EGL_NO_DISPLAY || !eglInitialize(egl_display, nullptr, nullptr)) {
		return false;
	}
	eglBindAPI(EGL_OPENGL_ES_API);
	const EGLint config_attribs[] = {
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE,
	};
	EGLConfig config;
	EGLint count = 0;
	if (!eglChooseConfig(egl_display, config_attribs, &config, 1, &count) || count < 1) {
		return false;
	}
	const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
	egl_context = eglCreateContext(egl_display, config, EGL_NO_CONTEXT, context_attribs);
	wl_surface_set_buffer_scale(surface, scale);
	egl_window = wl_egl_window_create(surface, width * scale, height * scale);
	egl_surface = eglCreateWindowSurface(egl_display, config,
		reinterpret_cast<EGLNativeWindowType>(egl_window), nullptr);
	if (egl_context == EGL_NO_CONTEXT || egl_surface == EGL_NO_SURFACE ||
			!eglMakeCurrent(egl_display, egl_surface, egl_surface, egl_context)) {
		return false;
	}
	// The loop paces itself on frame callbacks (see frame_callback), so a
	// swap never blocks waiting for one.
	eglSwapInterval(egl_display, 0);
	return renderer.init(options.regular_font.c_str(), options.bold_font.c_str());
}

/* ---- keys and focus ---- */

static bool arrow(uint32_t code, Direction &direction, float &dx, float &dy) {
	switch (code) {
	case KEY_LEFT: direction = Direction::Left; dx = -1; dy = 0; return true;
	case KEY_RIGHT: direction = Direction::Right; dx = 1; dy = 0; return true;
	case KEY_UP: direction = Direction::Up; dx = 0; dy = -1; return true;
	case KEY_DOWN: direction = Direction::Down; dx = 0; dy = 1; return true;
	}
	return false;
}

bool Core::State::focus_events(NodeId before) {
	NodeId after = tree.focused();
	if (after == before) {
		return false;
	}
	if (before) {
		bridge.push_event({Event::Unfocused, before});
	}
	if (after) {
		bridge.push_event({Event::Focused, after});
	}
	return true;
}

/* Moves the focus one step; an arrow with nowhere to go goes to the app. */
bool Core::State::navigate(uint32_t code, double now) {
	Direction direction;
	float dx, dy;
	arrow(code, direction, dx, dy);
	NodeId before = tree.focused();
	NodeId next = before ? tree.neighbour(direction) : 0;
	if (!next) {
		bridge.push_event({Event::Key, before, 0, 0, code, true});
		return false;
	}
	tree.focus(next, dx, dy, now);
	focus_events(before);
	dirty = true;
	return true;
}

void Core::State::key(uint32_t code, bool down) {
	double now = now_seconds();
	Direction direction;
	float dx, dy;
	if (arrow(code, direction, dx, dy)) {
		if (down) {
			repeat_key = navigate(code, now) && repeat_rate > 0 ? code : 0;
			repeat_next = now + repeat_delay / 1000.0;
		} else if (code == repeat_key) {
			repeat_key = 0;
		}
		return;
	}
	if (down) {
		repeat_key = 0;
	}
	NodeId focused = tree.focused();
	switch (code) {
	case KEY_OK:
	case KEY_SELECT:
	case KEY_ENTER:
	case KEY_KPENTER:
		/* Pressed and Released drive `pressed` as a touch does. */
		if (down && focused) {
			ok_node = focused;
			bridge.push_event({Event::Pressed, focused});
		} else if (!down && ok_node) {
			bridge.push_event({Event::Released, ok_node});
			bridge.push_event({Event::Activated, ok_node});
			ok_node = 0;
		} else if (!focused) {
			bridge.push_event({Event::Key, 0, 0, 0, code, down});
		}
		return;
	case KEY_BACK:
	case KEY_ESC:
		if (down) {
			bridge.push_event({Event::Back, focused});
		}
		return;
	}
	bridge.push_event({Event::Key, focused, 0, 0, code, down});
}

/* ---- drawing: each node's scale is about its own centre ---- */

void Core::State::draw(NodeId id, float alpha, float k, float tx, float ty) {
	Node *node = tree.get(id);
	if (!node) {
		return;
	}
	alpha *= node->opacity.value;
	if (alpha <= 0.002f) {
		return;
	}
	/* Focus lifts the node, and it leans the way the focus came from. */
	float focus = node->focus.value, lit = std::clamp(focus, 0.0f, 1.0f);
	float s = node->scale.value * (1 + (node->focus_scale - 1) * focus);
	float lean = node->focus_tilt * lit;
	float cx = node->x + node->width / 2, cy = node->y + node->height / 2;
	tx += k * (cx * (1 - s) + node->tx.value + node->tilt_x.value * lean);
	ty += k * (cy * (1 - s) + node->ty.value + node->tilt_y.value * lean);
	k *= s;

	float x = node->x * k + tx, y = node->y * k + ty;
	Material material;
	material.top = node->background.value;
	material.bottom = node->background_end.value;
	material.gloss = node->gloss.value;
	material.border = node->border_width * k;
	material.border_color = node->border_color.value;
	material.bevel = node->bevel.value;
	material.inner_shadow = node->inner_shadow.value * k;
	material.shadow = (node->shadow.value + node->focus_shadow * lit) * k;
	material.shadow_color = node->shadow_color.value;
	material.glow = node->glow.value * k;
	material.inner_glow = node->inner_glow.value * k;
	material.glow_color = node->glow_color.value;
	material.surface = node->surface;
	/* The sheen sits up and to the left and slides against the lean. */
	material.highlight = node->focus_highlight * lit;
	material.highlight_x = -0.3f - 0.5f * node->tilt_x.value;
	material.highlight_y = -0.6f - 0.5f * node->tilt_y.value;
	renderer.rect(x, y, node->width * k, node->height * k, node->radius * k, material, alpha);
	if (node->kind == Kind::Label) {
		Color color = node->text_color;
		color.a *= alpha;
		TextStyle style;
		style.shadow = node->text_shadow;
		style.shadow_offset = node->text_shadow_offset * k;
		style.glow = node->text_glow * k;
		style.glow_color = node->text_glow_color;
		renderer.text(x, y, node->text, node->font_size * k, node->bold, color, style);
	}
	if (node->kind == Kind::Image) {
		draw_image(*node, x, y, k, alpha);
	}
	if (node->kind == Kind::Plot) {
		Color color = node->text_color;
		color.a *= alpha;
		renderer.lines(x, y, node->width * k, node->height * k, node->points, color);
	}
	/* A scroll container moves its content; a lifted child is drawn last,
	 * over the neighbours it now overlaps. */
	tx -= k * node->scroll_x.value;
	ty -= k * node->scroll_y.value;
	std::vector<Node *> raised;
	for (NodeId child : node->children) {
		Node *c = tree.get(child);
		if (c && c->raised > 0.001f) {
			raised.push_back(c);
		} else {
			draw(child, alpha, k, tx, ty);
		}
	}
	std::stable_sort(raised.begin(), raised.end(),
		[](const Node *a, const Node *b) { return a->raised < b->raised; });
	for (Node *c : raised) {
		draw(c->id, alpha, k, tx, ty);
	}
}

bool Core::State::frame() {
	if (resized) {
		wl_surface_set_buffer_scale(surface, scale);
		wl_egl_window_resize(egl_window, width * scale, height * scale, 0, 0);
		resized = false;
	}
	renderer.begin(width * scale, height * scale, scale);
	tree.layout(width, height, renderer);
	NodeId before = tree.focused();
	tree.settle_focus(now_seconds());
	bool refocused = focus_events(before);
	tree.update_raised();
	if (Node *root = tree.get(tree.root())) {
		renderer.set_light(root->light.value * 0.0174533f);
	}
	draw(tree.root(), 1, 1, 0, 0);
	tree.settle();
	// Optional single client-surface capture for visual regression review.
	if (capture_path) {
		if (!capture_start) capture_start = now_seconds();
		if (now_seconds() - capture_start >= 2) {
			int w = width * scale, h = height * scale;
			if (w > 0 && h > 0 && w <= 4096 && h <= 4096) {
				std::vector<unsigned char> pixels(size_t(w) * h * 4);
				glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
				if (FILE *file = fopen(capture_path, "wb")) {
					fprintf(file, "P6\n%d %d\n255\n", w, h);
					for (int y = h - 1; y >= 0; --y)
						for (int x = 0; x < w; ++x)
							fwrite(&pixels[(size_t(y) * w + x) * 4], 1, 3, file);
					fclose(file);
				}
			}
			capture_path = nullptr;
		}
	}
	frame_callback = wl_surface_frame(surface);
	wl_callback_add_listener(frame_callback, &frame_listener, this);
	eglSwapBuffers(egl_display, egl_surface); // commits the callback with the frame
	if (trace) {
		double now = now_seconds();
		if (tracing) {
			trace_max_gap = std::max(trace_max_gap, now - trace_last);
			trace_frames++;
		}
		trace_last = now;
	}
	return refocused;
}

/* ---- images ---- */

void Core::State::sync_images() {
	std::unordered_set<std::string> shown;
	tree.for_each([&](Node &node) {
		if (node.kind != Kind::Image) {
			return;
		}
		if (node.source.empty()) {
			node.image_width = node.image_height = 0;
			node.reported.clear();
			return;
		}
		shown.insert(node.source);
		auto found = textures.find(node.source);
		if (found == textures.end()) {
			textures[node.source] = Texture{};
			loader->request(node.source);
			return;
		}
		const Texture &texture = found->second;
		if (texture.state == Texture::Loading || node.reported == node.source) {
			return;
		}
		bool ready = texture.state == Texture::Ready;
		node.image_width = ready ? texture.width : 0;
		node.image_height = ready ? texture.height : 0;
		node.reported = node.source;
		bridge.push_event({Event::ImageStatus, node.id, texture.width, texture.height,
			ready ? 1u : 2u, false});
		dirty = true;
	});
	for (auto it = textures.begin(); it != textures.end();) {
		if (it->second.state != Texture::Loading && !shown.count(it->first)) {
			renderer.release(it->second.id);
			it = textures.erase(it);
		} else {
			++it;
		}
	}
}

void Core::State::take_images() {
	std::vector<DecodedImage> images = loader->take();
	if (images.empty()) {
		return;
	}
	for (DecodedImage &image : images) {
		Texture &texture = textures[image.path];
		texture.width = float(image.width);
		texture.height = float(image.height);
		texture.id = image.error.empty() ?
			renderer.upload(image.texture_width, image.texture_height, image.pixels.data()) : 0;
		texture.state = texture.id ? Texture::Ready : Texture::Failed;
		if (image.error.empty() && !texture.id) {
			fprintf(stderr, "stardust: image %s: the GPU took no %dx%d texture\n",
				image.path.c_str(), image.texture_width, image.texture_height);
		}
	}
	sync_images();
}

/* fit: all of the picture, centred, in its aspect; crop: the box filled,
 * the overflow cut off evenly; stretch: the box filled, aspect ignored. */
void Core::State::draw_image(const Node &node, float x, float y, float k, float alpha) {
	auto found = textures.find(node.source);
	if (found == textures.end() || found->second.state != Texture::Ready) {
		return;
	}
	const Texture &texture = found->second;
	float w = node.width * k, h = node.height * k;
	float iw = texture.width, ih = texture.height;
	float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
	if (node.fill_mode == FillMode::Fit) {
		float fit = std::min(w / iw, h / ih);
		float dw = iw * fit, dh = ih * fit;
		x += (w - dw) / 2;
		y += (h - dh) / 2;
		w = dw;
		h = dh;
	} else if (node.fill_mode == FillMode::Crop) {
		float fill = std::max(w / iw, h / ih);
		float fu = w / (iw * fill), fv = h / (ih * fill);
		u0 = 0.5f - fu / 2;
		u1 = 0.5f + fu / 2;
		v0 = 0.5f - fv / 2;
		v1 = 0.5f + fv / 2;
	}
	renderer.image(x, y, w, h, node.radius * k, texture.id, u0, v0, u1, v1, alpha);
}

/* ---- the render thread ---- */

void Core::State::run() {
	bool animating = false;
	/* Textures up to 2048 px a side: enough for a 1080p screen, and kind to
	 * the memory of a TV box. */
	loader = std::make_unique<ImageLoader>(bridge.wake_core,
		std::min(2048, renderer.max_texture_size()));
	while (running) {
		auto mutations = bridge.take_mutations();
		double now = now_seconds();
		bool images = false;
		for (const auto &mutation : mutations) {
			tree.apply(mutation, now);
			images |= mutation.op == Mutation::Destroy ||
				(mutation.op == Mutation::Set && mutation.prop == Prop::Source);
		}
		if (images) {
			sync_images();
		}
		take_images();
		dirty |= !mutations.empty();
		bool was_animating = animating;
		animating = tree.step(now);
		if (trace && animating && !tracing) {
			tracing = true;
			trace_start = trace_last = now;
			trace_frames = 0;
			trace_max_gap = 0;
		} else if (trace && !animating && was_animating && tracing) {
			tracing = false;
			double length = trace_last - trace_start;
			fprintf(stderr, "stardust trace: animation %.3f s, %d frames, mean %.1f ms, "
				"longest gap %.1f ms\n", length, trace_frames,
				trace_frames ? length * 1000 / trace_frames : 0.0, trace_max_gap * 1000);
		}
		bool ready = configured && !frame_callback; // the compositor wants a frame
		if ((dirty || animating) && ready) {
			// A focus that settled during layout starts its animation in
			// the next frame.
			dirty = frame();
		}
		if (!running) break;

		while (wl_display_prepare_read(display) != 0) {
			if (wl_display_dispatch_pending(display) < 0) return;
		}
		wl_display_flush(display);
		pollfd fds[2] = {{wl_display_get_fd(display), POLLIN, 0}, {wake_fd, POLLIN, 0}};
		// Waiting for a frame callback is waiting for Wayland events.
		int timeout = (animating || dirty) && configured && !frame_callback ? 0 : -1;
		if (repeat_key) {
			int wait = std::max(0, int((repeat_next - now_seconds()) * 1000));
			timeout = timeout < 0 ? wait : std::min(timeout, wait);
		}
		if (poll(fds, 2, timeout) < 0 && errno != EINTR) {
			wl_display_cancel_read(display);
			break;
		}
		if (fds[0].revents & POLLIN) {
			wl_display_read_events(display);
		} else {
			wl_display_cancel_read(display);
		}
		if (fds[0].revents & (POLLERR | POLLHUP)) {
			bridge.push_event({Event::Closed});
			break;
		}
		if (fds[1].revents & POLLIN) {
			uint64_t count;
			ssize_t ignored = read(wake_fd, &count, sizeof(count));
			(void)ignored;
		}
		wl_display_dispatch_pending(display);
		if (repeat_key && now_seconds() >= repeat_next) {
			int rate = std::clamp(repeat_rate, 1, max_focus_repeat);
			repeat_next = now_seconds() + 1.0 / rate; // a late frame delays, never bunches
			if (!navigate(repeat_key, now_seconds())) {
				repeat_key = 0; // at the edge: stop instead of repeating into the app
			}
		}
	}
}

void Core::State::teardown() {
	loader.reset(); // joins the loader thread before the GL context goes
	for (auto &entry : textures) {
		renderer.release(entry.second.id);
	}
	textures.clear();
	if (egl_display != EGL_NO_DISPLAY) {
		eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (egl_surface != EGL_NO_SURFACE) {
			eglDestroySurface(egl_display, egl_surface);
		}
		if (egl_context != EGL_NO_CONTEXT) {
			eglDestroyContext(egl_display, egl_context);
		}
		eglTerminate(egl_display);
	}
	if (egl_window) {
		wl_egl_window_destroy(egl_window);
	}
	if (display) {
		if (frame_callback) {
			wl_callback_destroy(frame_callback);
		}
		wl_display_disconnect(display);
	}
	if (wake_fd >= 0) {
		close(wake_fd);
	}
}

/* ---- Core ---- */

Core::Core(Bridge &bridge, CoreOptions options) : bridge_(bridge), options_(std::move(options)) {}

Core::~Core() {
	stop();
}

bool Core::start() {
	state_ = std::make_unique<State>(bridge_, options_);
	state_->wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	int fd = state_->wake_fd;
	bridge_.wake_core = [fd] {
		uint64_t one = 1;
		ssize_t ignored = write(fd, &one, sizeof(one));
		(void)ignored;
	};
	std::promise<bool> ready;
	auto started = ready.get_future();
	thread_ = std::thread([this, &ready] {
		State &s = *state_;
		bool ok = s.connect() && s.create_gl();
		ready.set_value(ok);
		if (ok) {
			s.run();
		}
		s.teardown();
	});
	if (!started.get()) {
		thread_.join();
		return false;
	}
	return true;
}

void Core::stop() {
	if (thread_.joinable()) {
		state_->running = false;
		if (bridge_.wake_core) {
			bridge_.wake_core();
		}
		// An occluded surface may be waiting inside EGL for a frame callback.
		// eventfd cannot wake that wait; disconnect only our client at shutdown.
		if (state_->interrupt_fd >= 0) shutdown(state_->interrupt_fd, SHUT_RDWR);
		thread_.join();
	}
}

} // namespace stardust
