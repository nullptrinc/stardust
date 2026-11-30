/* SPDX-License-Identifier: MIT */
#include "images.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <utility>
#ifdef STARDUST_PNG
#include <png.h>
#endif
#ifdef STARDUST_JPEG
#include <jpeglib.h>
#endif

namespace stardust {

namespace {

/* Decoding at full size first: a limit on memory, not on the picture. */
constexpr long max_decoded_pixels = 24L * 1024 * 1024;

bool fail(DecodedImage &out, const std::string &error) {
	out.error = error;
	out.pixels.clear();
	return false;
}

#ifdef STARDUST_PNG
bool decode_png(const std::string &path, DecodedImage &out, std::vector<uint8_t> &rgba) {
	png_image image;
	memset(&image, 0, sizeof(image));
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_file(&image, path.c_str())) {
		return fail(out, image.message);
	}
	if (long(image.width) * long(image.height) > max_decoded_pixels) {
		png_image_free(&image);
		return fail(out, "too large");
	}
	image.format = PNG_FORMAT_RGBA;
	rgba.resize(PNG_IMAGE_SIZE(image));
	if (!png_image_finish_read(&image, nullptr, rgba.data(), 0, nullptr)) {
		return fail(out, image.message);
	}
	out.width = int(image.width);
	out.height = int(image.height);
	return true;
}
#endif

#ifdef STARDUST_JPEG
struct JpegError {
	jpeg_error_mgr manager;
	jmp_buf escape;
	char message[JMSG_LENGTH_MAX];
};

void jpeg_fail(j_common_ptr info) {
	auto *error = reinterpret_cast<JpegError *>(info->err);
	info->err->format_message(info, error->message);
	longjmp(error->escape, 1);
}

/* libjpeg scales by 1/2, 1/4 or 1/8 while decoding: far cheaper on a TV box
 * than decoding a camera picture whole and shrinking it afterwards. */
bool decode_jpeg(const std::string &path, int max_side, DecodedImage &out,
		std::vector<uint8_t> &rgba) {
	FILE *file = fopen(path.c_str(), "rb");
	if (!file) {
		return fail(out, strerror(errno));
	}
	jpeg_decompress_struct info;
	JpegError error;
	std::vector<uint8_t> row; // before setjmp: a longjmp must not skip its destructor
	info.err = jpeg_std_error(&error.manager);
	error.manager.error_exit = jpeg_fail;
	if (setjmp(error.escape)) {
		jpeg_destroy_decompress(&info);
		fclose(file);
		return fail(out, error.message);
	}
	jpeg_create_decompress(&info);
	jpeg_stdio_src(&info, file);
	jpeg_read_header(&info, TRUE);
	out.width = int(info.image_width);
	out.height = int(info.image_height);
	unsigned largest = std::max(info.image_width, info.image_height);
	info.scale_num = 1;
	info.scale_denom = 1;
	while (info.scale_denom < 8 && largest / (info.scale_denom * 2) >= unsigned(max_side)) {
		info.scale_denom *= 2;
	}
	info.out_color_space = JCS_RGB;
	jpeg_start_decompress(&info);
	long w = info.output_width, h = info.output_height;
	if (w * h > max_decoded_pixels) {
		jpeg_destroy_decompress(&info);
		fclose(file);
		return fail(out, "too large");
	}
	row.resize(size_t(w) * 3);
	rgba.resize(size_t(w) * h * 4);
	while (info.output_scanline < info.output_height) {
		JSAMPROW line = row.data();
		long y = info.output_scanline;
		jpeg_read_scanlines(&info, &line, 1);
		uint8_t *to = &rgba[size_t(y) * w * 4];
		for (long x = 0; x < w; x++) {
			to[x * 4] = row[x * 3];
			to[x * 4 + 1] = row[x * 3 + 1];
			to[x * 4 + 2] = row[x * 3 + 2];
			to[x * 4 + 3] = 255;
		}
	}
	jpeg_finish_decompress(&info);
	jpeg_destroy_decompress(&info);
	fclose(file);
	out.texture_width = int(w); // decoded size, before any further shrinking
	out.texture_height = int(h);
	return true;
}
#endif

/* Averages every source pixel into the smaller picture (a box filter). */
std::vector<uint8_t> shrink(const std::vector<uint8_t> &from, int w, int h, int tw, int th) {
	std::vector<uint8_t> to(size_t(tw) * th * 4);
	std::vector<uint32_t> sums(size_t(tw) * 4);
	std::vector<uint32_t> counts(tw);
	int ty = 0;
	for (int y = 0; y <= h; y++) {
		int row = y < h ? int(long(y) * th / h) : th;
		if (row != ty) {
			/* Rows start..y-1 made target row ty. */
			for (int x = 0; x < tw; x++) {
				uint32_t n = std::max(1u, counts[x]);
				for (int c = 0; c < 4; c++) {
					to[(size_t(ty) * tw + x) * 4 + c] = uint8_t((sums[x * 4 + c] + n / 2) / n);
				}
			}
			std::fill(sums.begin(), sums.end(), 0);
			std::fill(counts.begin(), counts.end(), 0);
			ty = row;
		}
		if (y == h) {
			break;
		}
		const uint8_t *line = &from[size_t(y) * w * 4];
		for (int x = 0; x < w; x++) {
			int col = int(long(x) * tw / w);
			for (int c = 0; c < 4; c++) {
				sums[col * 4 + c] += line[x * 4 + c];
			}
			counts[col]++;
		}
	}
	return to;
}

} // namespace

bool decode_image(const std::string &path, int max_side, DecodedImage &out) {
	out = {};
	out.path = path;
	unsigned char magic[8] = {0};
	FILE *file = fopen(path.c_str(), "rb");
	if (!file) {
		return fail(out, strerror(errno));
	}
	size_t got = fread(magic, 1, sizeof(magic), file);
	fclose(file);
	std::vector<uint8_t> rgba;
	bool ok = false;
	if (got >= 8 && memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0) {
#ifdef STARDUST_PNG
		ok = decode_png(path, out, rgba);
#else
		return fail(out, "built without PNG support");
#endif
	} else if (got >= 3 && magic[0] == 0xff && magic[1] == 0xd8 && magic[2] == 0xff) {
#ifdef STARDUST_JPEG
		ok = decode_jpeg(path, max_side, out, rgba);
#else
		return fail(out, "built without JPEG support");
#endif
	} else {
		return fail(out, "not a PNG or JPEG file");
	}
	if (!ok) {
		return false;
	}
	int w = out.texture_width ? out.texture_width : out.width;
	int h = out.texture_height ? out.texture_height : out.height;
	if (w <= 0 || h <= 0) {
		return fail(out, "empty image");
	}
	int tw = w, th = h;
	if (std::max(w, h) > max_side) {
		double k = double(max_side) / std::max(w, h);
		tw = std::max(1, int(std::lround(w * k)));
		th = std::max(1, int(std::lround(h * k)));
		rgba = shrink(rgba, w, h, tw, th);
	}
	/* Stardust blends premultiplied colours. */
	for (size_t i = 0; i < rgba.size(); i += 4) {
		unsigned a = rgba[i + 3];
		if (a != 255) {
			rgba[i] = uint8_t((rgba[i] * a + 127) / 255);
			rgba[i + 1] = uint8_t((rgba[i + 1] * a + 127) / 255);
			rgba[i + 2] = uint8_t((rgba[i + 2] * a + 127) / 255);
		}
	}
	out.texture_width = tw;
	out.texture_height = th;
	out.pixels = std::move(rgba);
	return true;
}

ImageLoader::ImageLoader(std::function<void()> wake, int max_side)
		: wake_(std::move(wake)), max_side_(max_side) {
	thread_ = std::thread([this] { run(); });
}

ImageLoader::~ImageLoader() {
	{
		std::lock_guard<std::mutex> lock(mutex_);
		stop_ = true;
	}
	ready_.notify_one();
	thread_.join();
}

void ImageLoader::request(const std::string &path) {
	{
		std::lock_guard<std::mutex> lock(mutex_);
		queue_.push_back(path);
	}
	ready_.notify_one();
}

std::vector<DecodedImage> ImageLoader::take() {
	std::lock_guard<std::mutex> lock(mutex_);
	return std::exchange(results_, {});
}

void ImageLoader::run() {
	for (;;) {
		std::string path;
		{
			std::unique_lock<std::mutex> lock(mutex_);
			ready_.wait(lock, [this] { return stop_ || !queue_.empty(); });
			if (stop_) {
				return;
			}
			path = std::move(queue_.front());
			queue_.pop_front();
		}
		DecodedImage image;
		if (!decode_image(path, max_side_, image)) {
			fprintf(stderr, "stardust: image %s: %s\n", path.c_str(), image.error.c_str());
		}
		{
			std::lock_guard<std::mutex> lock(mutex_);
			results_.push_back(std::move(image));
		}
		if (wake_) {
			wake_();
		}
	}
}

} // namespace stardust
