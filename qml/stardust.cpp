/* SPDX-License-Identifier: MIT */
#include <QCoreApplication>
#include <QQmlContext>
#include <QQmlEngine>
#include <QFile>
#include <QFileInfo>
#include <png.h>
#include <QElapsedTimer>
#include <QMetaMethod>
#include <QMetaProperty>
#include <cstdio>
#include <algorithm>
#include "stardust.h"

using stardust::Mutation;
using stardust::Prop;
using stardust::Value;

namespace {

/* "#RRGGBB" or "#AARRGGBB"; anything else is transparent. */
stardust::Color parse_color(const QString &text) {
	QString hex = text.startsWith('#') ? text.mid(1) : text;
	bool ok = false;
	uint32_t value = hex.toUInt(&ok, 16);
	if (!ok || (hex.size() != 6 && hex.size() != 8)) {
		return {};
	}
	return stardust::Color::rgb(hex.size() == 6 ? 0xff000000 | value : value);
}

int parse_enum(const QString &text, std::initializer_list<const char *> names) {
	int index = 0;
	for (const char *name : names) {
		if (text == QLatin1String(name)) {
			return index;
		}
		index++;
	}
	return 0;
}

// Only the QML thread touches the filesystem. Live nodes share immutable pixels.
stardust::BitmapPtr load_png(const QUrl &url) {
	if (url.isEmpty()) return {};
	const QString path = url.toLocalFile();
	if (!url.isLocalFile() || !QFileInfo(path).isFile()) {
		qWarning() << "Image: expected a local PNG file:" << url;
		return {};
	}
	static QHash<QString, std::weak_ptr<const stardust::Bitmap>> cache;
	if (auto existing = cache.value(path).lock()) return existing;
	cache.removeIf([](auto it) { return it.value().expired(); });

	png_image image{};
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_file(&image, QFile::encodeName(path).constData())) {
		qWarning() << "Image:" << path << image.message;
		png_image_free(&image);
		return {};
	}
	if (image.width > 4096 || image.height > 4096 || image.width * image.height > 4194304) {
		qWarning() << "Image: PNG exceeds size limit:" << path;
		png_image_free(&image);
		return {};
	}
	image.format = PNG_FORMAT_RGBA;
	auto bitmap = std::make_shared<stardust::Bitmap>();
	bitmap->width = image.width;
	bitmap->height = image.height;
	auto &pixels = bitmap->rgba;
	pixels.resize(PNG_IMAGE_SIZE(image));
	if (!png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr)) {
		qWarning() << "Image:" << path << image.message;
		png_image_free(&image);
		return {};
	}
	png_image_free(&image);
	for (size_t i = 0; i < pixels.size(); i += 4)
		for (int c = 0; c < 3; ++c)
			pixels[i+c] = (pixels[i+c] * pixels[i+3] + 127) / 255;
	cache.insert(path, bitmap);
	return bitmap;
}

/* Maps a QML property to the render core's property and value. */
bool convert(SdNode *node, const char *name, const QVariant &value, Prop &prop, Value &out) {
	if (node->kind() == stardust::Kind::Slider && qstrcmp(name, "position") == 0) {
		prop = Prop::Position;
		out = value.toFloat();
		return true;
	}
	if (node->kind() == stardust::Kind::Image) {
		if (qstrcmp(name, "source") == 0) {
			prop = Prop::Bitmap;
			QUrl url = value.toUrl();
			if (!url.isEmpty() && qmlContext(node)) url = qmlContext(node)->resolvedUrl(url);
			out = load_png(url);
			return true;
		}
		if (qstrcmp(name, "fillMode") == 0) {
			prop = Prop::FillMode;
			out = parse_enum(value.toString(), {"fit", "crop", "stretch"});
			return true;
		}
	}
	if (qstrcmp(name, "points") == 0) {
		prop = Prop::Points;
		std::vector<float> points;
		const auto list = value.toList();
		const auto count = std::min(list.size(), qsizetype(16384));
		points.reserve(count);
		for (qsizetype i = 0; i < count; ++i) points.push_back(list[i].toFloat());
		out = std::move(points);
		return true;
	}
	struct Entry {
		const char *name;
		Prop prop;
		enum { Float, Int, Bool, Color, Text, LayoutKind, Direction, Alignment, SurfaceKind } type;
	};
	static const Entry entries[] = {
		{"background", Prop::Background, Entry::Color},
		{"radius", Prop::Radius, Entry::Float},
		{"opacity", Prop::Opacity, Entry::Float},
		{"scale", Prop::Scale, Entry::Float},
		{"translationX", Prop::TranslationX, Entry::Float},
		{"translationY", Prop::TranslationY, Entry::Float},
		{"layout", Prop::Layout, Entry::LayoutKind},
		{"orientation", Prop::Orientation, Entry::Direction},
		{"spacing", Prop::Spacing, Entry::Float},
		{"padding", Prop::Padding, Entry::Float},
		{"preferredWidth", Prop::PreferredWidth, Entry::Float},
		{"preferredHeight", Prop::PreferredHeight, Entry::Float},
		{"horizontalAlignment", Prop::HorizontalAlign, Entry::Alignment},
		{"verticalAlignment", Prop::VerticalAlign, Entry::Alignment},
		{"animated", Prop::Animated, Entry::Bool},
		{"duration", Prop::Duration, Entry::Int},
		{"text", Prop::Text, Entry::Text},
		{"textColor", Prop::TextColor, Entry::Color},
		{"fontSize", Prop::FontSize, Entry::Float},
		{"bold", Prop::Bold, Entry::Bool},
		{"backgroundEnd", Prop::BackgroundEnd, Entry::Color},
		{"gloss", Prop::Gloss, Entry::Float},
		{"borderWidth", Prop::BorderWidth, Entry::Float},
		{"borderColor", Prop::BorderColor, Entry::Color},
		{"bevel", Prop::Bevel, Entry::Float},
		{"innerShadow", Prop::InnerShadow, Entry::Float},
		{"shadow", Prop::Shadow, Entry::Float},
		{"shadowColor", Prop::ShadowColor, Entry::Color},
		{"glow", Prop::Glow, Entry::Float},
		{"innerGlow", Prop::InnerGlow, Entry::Float},
		{"glowColor", Prop::GlowColor, Entry::Color},
		{"material", Prop::Material, Entry::SurfaceKind},
		{"textShadow", Prop::TextShadowColor, Entry::Color},
		{"textShadowOffset", Prop::TextShadowOffset, Entry::Float},
		{"textGlow", Prop::TextGlow, Entry::Float},
		{"textGlowColor", Prop::TextGlowColor, Entry::Color},
		{"lightAngle", Prop::LightAngle, Entry::Float},
	};
	for (const Entry &entry : entries) {
		if (qstrcmp(entry.name, name) != 0) {
			continue;
		}
		prop = entry.prop;
		switch (entry.type) {
		case Entry::Float: out = float(value.toDouble()); break;
		case Entry::Int: out = float(value.toInt()); break;
		case Entry::Bool: out = value.toBool() ? 1 : 0; break;
		case Entry::Color: out = parse_color(value.toString()); break;
		case Entry::Text: out = value.toString().toStdString(); break;
		case Entry::LayoutKind: out = parse_enum(value.toString(), {"stack", "dock"}); break;
		case Entry::Direction: out = parse_enum(value.toString(), {"vertical", "horizontal"}); break;
		case Entry::Alignment:
			out = parse_enum(value.toString(), {"fill", "start", "center", "end"});
			break;
		case Entry::SurfaceKind:
			out = parse_enum(value.toString(), {"plain", "brushed", "chrome", "lunar"});
			break;
		}
		return true;
	}
	return false;
}

} // namespace

/* ---- SdNode ---- */

SdNode::SdNode(QObject *parent) : QObject(parent) {}

QQmlListProperty<SdNode> SdNode::nodes() {
	return QQmlListProperty<SdNode>(this, nullptr, &SdNode::append, &SdNode::count,
		&SdNode::at, nullptr);
}

void SdNode::append(QQmlListProperty<SdNode> *list, SdNode *node) {
	auto *self = static_cast<SdNode *>(list->object);
	node->parent_node_ = self;
	self->children_.append(node);
}

qsizetype SdNode::count(QQmlListProperty<SdNode> *list) {
	return static_cast<SdNode *>(list->object)->children_.size();
}

SdNode *SdNode::at(QQmlListProperty<SdNode> *list, qsizetype index) {
	return static_cast<SdNode *>(list->object)->children_.at(index);
}

/* Every property with a change signal reports to one slot. */
void SdNode::classBegin() {
	const QMetaObject *meta = metaObject();
	const QMetaMethod slot = meta->method(meta->indexOfSlot("propertyChanged()"));
	for (int i = QObject::staticMetaObject.propertyCount(); i < meta->propertyCount(); i++) {
		QMetaProperty property = meta->property(i);
		if (property.hasNotifySignal()) {
			connect(this, property.notifySignal(), this, slot);
		}
	}
}

void SdNode::propertyChanged() {
	SdApp *app = SdApp::instance();
	if (!app->live() || !id) {
		return; // the initial values go out with the node's creation
	}
	int signal = senderSignalIndex();
	const QMetaObject *meta = metaObject();
	for (int i = QObject::staticMetaObject.propertyCount(); i < meta->propertyCount(); i++) {
		QMetaProperty property = meta->property(i);
		if (property.notifySignalIndex() != signal) {
			continue;
		}
		Prop prop;
		Value value;
		if (convert(this, property.name(), property.read(this), prop, value)) {
			app->post({Mutation::Set, id, 0, stardust::Kind::Container, prop, std::move(value)});
		}
	}
}

bool SdNode::handlesClicked() const {
	return isSignalConnected(QMetaMethod::fromSignal(&SdNode::clicked));
}

void SdNode::setPressed(bool pressed) {
	if (pressed_ != pressed) {
		pressed_ = pressed;
		emit pressedChanged();
	}
}

/* ---- SdTimer ---- */

SdTimer::SdTimer(QObject *parent) : QObject(parent) {
	timer_.setInterval(1000);
	timer_.setSingleShot(true);
	connect(&timer_, &QTimer::timeout, this, [this] {
		emit triggered();
		if (timer_.isSingleShot()) {
			emit runningChanged();
		}
	});
}

void SdTimer::setInterval(int interval) {
	if (interval != timer_.interval()) {
		timer_.setInterval(interval);
		emit intervalChanged();
	}
}

void SdTimer::setRunning(bool running) {
	if (running == timer_.isActive()) {
		return;
	}
	running ? timer_.start() : timer_.stop();
	emit runningChanged();
}

void SdTimer::setRepeat(bool repeat) {
	if (repeat == !timer_.isSingleShot()) {
		return;
	}
	timer_.setSingleShot(!repeat);
	emit repeatChanged();
}

void SdTimer::restart() {
	timer_.start();
	emit runningChanged();
}

/* ---- SdApp ---- */

SdApp *SdApp::instance() {
	static SdApp app;
	return &app;
}

void SdApp::create(SdNode *node, stardust::NodeId parent) {
	node->id = ++last_id_;
	nodes_.insert(node->id, node);
	batch_.push_back({Mutation::Create, node->id, 0, node->kind()});
	const QMetaObject *meta = node->metaObject();
	for (int i = QObject::staticMetaObject.propertyCount(); i < meta->propertyCount(); i++) {
		QMetaProperty property = meta->property(i);
		Prop prop;
		Value value;
		if (convert(node, property.name(), property.read(node), prop, value)) {
			batch_.push_back({Mutation::Set, node->id, 0, stardust::Kind::Container, prop,
				std::move(value)});
		}
	}
	batch_.push_back({Mutation::Append, node->id, parent});
	for (SdNode *child : node->children()) {
		create(child, node->id);
	}
}

bool SdApp::start(SdWindow *window) {
	stardust::CoreOptions options;
	options.title = window->title_.toStdString();
	options.app_id = window->app_id_.toStdString();
	core_ = std::make_unique<stardust::Core>(bridge_, options);
	bridge_.on_event = [this] {
		QMetaObject::invokeMethod(this, &SdApp::drainEvents, Qt::QueuedConnection);
	};
	if (!core_->start()) {
		return false;
	}
	create(window, 0);
	live_ = true;
	flush();
	window_ = window;
	auto updateInput = [this, window] {
		Mutation m{Mutation::InputMode, ++input_serial_};
		m.value = window->input_mode_.toStdString();
		post(std::move(m));
	};
	connect(window, &SdWindow::inputModeChanged, this, updateInput);
	updateInput();
	return true;
}

void SdApp::post(Mutation mutation) {
	/* Straight to the render core: a handler that then blocks (or runs long)
	 * must not hold back what it already changed. The core picks up every
	 * mutation waiting at the start of a frame, so a binding cascade still
	 * lands in one frame. */
	bridge_.post(std::move(mutation));
}

void SdApp::stop() {
	live_ = false;
	if (core_) core_->stop();
	bridge_.on_event = {};
	bridge_.wake_core = {};
	core_.reset();
}

void SdApp::flush() {
	flush_scheduled_ = false;
	if (!batch_.empty()) {
		bridge_.post(std::exchange(batch_, {}));
	}
}

void SdApp::tapFirstClickable() {
	for (stardust::NodeId id = 1; id <= last_id_; id++) {
		SdNode *node = nodes_.value(id);
		if (node && node->handlesClicked()) {
			QElapsedTimer timer;
			timer.start();
			emit node->clicked();
			fprintf(stderr, "stardust trace: node %u onClicked ran %lld ms on the QML thread\n",
				id, (long long)timer.elapsed());
			return;
		}
	}
}

void SdApp::drainEvents() {
	for (const stardust::Event &event : bridge_.take_events()) {
		if (event.type == stardust::Event::Closed) {
			QCoreApplication::quit();
			return;
		}
		if (event.type == stardust::Event::Text || event.type == stardust::Event::Backspace ||
				event.type == stardust::Event::CursorLeft || event.type == stardust::Event::CursorRight ||
				event.type == stardust::Event::Return) {
			if (event.node != input_serial_) continue;
			if (event.type == stardust::Event::Text) emit window_->textCommitted(QString::fromStdString(event.text));
			else if (event.type == stardust::Event::Backspace) emit window_->backspace();
			else if (event.type == stardust::Event::Return) emit window_->accepted();
			else emit window_->cursorMoved(event.type == stardust::Event::CursorLeft ? -1 : 1);
			continue;
		}
		SdNode *node = nodes_.value(event.node);
		if (event.type == stardust::Event::SliderMoved || event.type == stardust::Event::SliderCommitted) {
			if (auto *slider = qobject_cast<SdSlider *>(node)) {
				if (event.type == stardust::Event::SliderMoved) emit slider->moved(event.x);
				else emit slider->committed(event.x);
			}
			continue;
		}
		/* pressed holds for the touched node and all its ancestors. */
		for (SdNode *n = node; n && event.type != stardust::Event::Clicked; n = n->parentNode()) {
			n->setPressed(event.type == stardust::Event::Pressed);
		}
		if (event.type == stardust::Event::Clicked) {
			/* The nearest ancestor that handles onClicked gets it. */
			for (SdNode *n = node; n; n = n->parentNode()) {
				if (n->handlesClicked()) {
					emit n->clicked();
					break;
				}
			}
		}
	}
}
