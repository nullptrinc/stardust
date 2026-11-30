/* SPDX-License-Identifier: MIT */
/*
 * Image files for the render core: PNG (libpng) and JPEG (libjpeg), decoded
 * on a thread of their own so a large picture never stalls a frame, scaled
 * down to fit a texture, as premultiplied RGBA ready for glTexImage2D.
 */
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stardust {

struct DecodedImage {
	std::string path;
	int width = 0, height = 0; // the file's own size
	int texture_width = 0, texture_height = 0; // of pixels, at most max_side each
	std::vector<uint8_t> pixels; // premultiplied RGBA, rows top to bottom
	std::string error; // empty on success
};

/* Decodes path into out; false and out.error when it cannot. */
bool decode_image(const std::string &path, int max_side, DecodedImage &out);

class ImageLoader {
public:
	/* wake is called from the loader thread whenever results are ready. */
	ImageLoader(std::function<void()> wake, int max_side);
	~ImageLoader();
	void request(const std::string &path);
	std::vector<DecodedImage> take();

private:
	void run();

	std::function<void()> wake_;
	int max_side_;
	std::mutex mutex_;
	std::condition_variable ready_;
	std::deque<std::string> queue_;
	std::vector<DecodedImage> results_;
	bool stop_ = false;
	std::thread thread_;
};

} // namespace stardust
