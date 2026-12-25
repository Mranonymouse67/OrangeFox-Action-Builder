// Anti-aliased rounded boxes and line icons on top of gr_fill.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "minuitwrp/minui.h"

namespace foxdraw {
struct Rect {
	int x = 0, y = 0, w = 0, h = 0;
	bool Has(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

inline void Color(uint32_t rgb, int alpha = 255) {
	gr_color((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, alpha);
}

inline void Box(const Rect& r, int radius, uint32_t rgb) {
	if (r.w <= 0 || r.h <= 0) return;
	radius = std::max(0, std::min(radius, std::min(r.w, r.h) / 2));
	Color(rgb);
	gr_fill(r.x, r.y + radius, r.w, r.h - 2 * radius);
	for (int i = 0; i < radius; i++) {
		const float dy = radius - i - 0.5f;
		const float inset = radius - std::sqrt(radius * radius - dy * dy);
		const int solid = static_cast<int>(std::ceil(inset));
		const int alpha = static_cast<int>((solid - inset) * 255);
		for (int row : {r.y + i, r.y + r.h - 1 - i}) {
			Color(rgb);
			gr_fill(r.x + solid, row, r.w - 2 * solid, 1);
			if (solid > 0 && alpha > 0) {
				Color(rgb, alpha);
				gr_fill(r.x + solid - 1, row, 1, 1);
				gr_fill(r.x + r.w - solid, row, 1, 1);
			}
		}
	}
}

// A box with a one-or-two pixel outline.
inline void Outlined(const Rect& r, int radius, uint32_t fill, uint32_t line, int width = 2) {
	Box(r, radius, line);
	Box({r.x + width, r.y + width, r.w - 2 * width, r.h - 2 * width}, radius - width, fill);
}

enum IconId { kBack, kForward, kReload, kHome, kDownload, kSettings, kClose, kGlobe, kWifi, kMobile, kNet, kPhoneLink, kRom, kIconCount };

// Coverage of one pixel, from 4x4 samples of an inside(x, y) test.
template <class F>
inline void Smooth(int x0, int y0, int x1, int y1, uint32_t rgb, F inside) {
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++) {
			int hit = 0;
			for (int i = 0; i < 16; i++) hit += inside(x + (i % 4 + 0.5f) / 4, y + (i / 4 + 0.5f) / 4);
			if (!hit) continue;
			Color(rgb, hit * 255 / 16);
			gr_fill(x, y, 1, 1);
		}
}

// Solid Wi-Fi fan, as on Android: it fills from the tip with the signal level (0..4).
inline void WifiFan(int cx, int cy, int size, int level, uint32_t on, uint32_t off) {
	const float r = size * 0.66f, tip = cy + r / 2;
	const float fill = level <= 0 ? 0 : r * (0.34f + 0.165f * std::min(level, 4));
	for (int lit = 0; lit < 2; lit++)
		Smooth(cx - static_cast<int>(r), static_cast<int>(tip - r) - 1, cx + static_cast<int>(r) + 1,
		       static_cast<int>(tip) + 1, lit ? on : off, [&](float x, float y) {
			       const float dx = x - cx, up = tip - y, d = dx * dx + up * up;
			       if (up < 0 || std::fabs(dx) > up * 0.98f) return false;
			       return lit ? d <= fill * fill : d <= r * r && d > fill * fill;
		       });
}

inline void Triangle(float ax, float ay, float bx, float by, float cx, float cy, uint32_t rgb) {
	auto side = [](float px, float py, float qx, float qy, float x, float y) {
		return (qx - px) * (y - py) - (qy - py) * (x - px);
	};
	Smooth(static_cast<int>(std::min({ax, bx, cx})), static_cast<int>(std::min({ay, by, cy})),
	       static_cast<int>(std::max({ax, bx, cx})) + 1, static_cast<int>(std::max({ay, by, cy})) + 1, rgb,
	       [&](float x, float y) {
		       const float u = side(ax, ay, bx, by, x, y), v = side(bx, by, cx, cy, x, y),
		                   w = side(cx, cy, ax, ay, x, y);
		       return (u >= 0 && v >= 0 && w >= 0) || (u <= 0 && v <= 0 && w <= 0);
	       });
}

// Icons are rasterised once per size into runs, so a frame only replays fills.
class Icon {
 public:
	void Draw(IconId id, int cx, int cy, int size, uint32_t rgb, int opacity = 255) {
		if (size != size_) Build(id, size);
		for (const Run& r : runs_) {
			Color(rgb, r.alpha * opacity / 255);
			gr_fill(cx - size / 2 + r.x, cy - size / 2 + r.y, r.len, 1);
		}
	}

 private:
	struct Run { short x, y, len; unsigned char alpha; };
	struct Seg { float x0, y0, x1, y1; };
	std::vector<Run> runs_;
	int size_ = 0;

	// Shapes are described on a 24x24 grid.
	static std::vector<Seg> Shape(IconId id) {
		std::vector<Seg> s;
		auto path = [&s](std::initializer_list<float> p) {
			for (const float* v = p.begin(); v + 3 < p.end(); v += 2)
				s.push_back({v[0], v[1], v[2], v[3]});
		};
		auto arc = [&s](float cx, float cy, float radius, float from, float to) {
			const int steps = 24;
			float px = 0, py = 0;
			for (int i = 0; i <= steps; i++) {
				const float a = (from + (to - from) * i / steps) * 3.14159265f / 180;
				const float x = cx + radius * std::cos(a), y = cy + radius * std::sin(a);
				if (i) s.push_back({px, py, x, y});
				px = x;
				py = y;
			}
		};
		switch (id) {
			case kBack: path({15, 5, 8, 12, 15, 19}); break;
			case kForward: path({9, 5, 16, 12, 9, 19}); break;
			case kReload: arc(12, 12, 8, 20, 320); path({18.5f, 2.5f, 18.5f, 7.5f, 13.5f, 7.5f}); break;
			case kHome:
				path({3, 11, 12, 3.5f, 21, 11});
				path({5.5f, 9.5f, 5.5f, 20, 18.5f, 20, 18.5f, 9.5f});
				break;
			case kDownload:
				path({12, 3, 12, 15});
				path({7, 10, 12, 15, 17, 10});
				path({4, 20.5f, 20, 20.5f});
				break;
			case kSettings:
				arc(12, 12, 3, 0, 360);
				arc(12, 12, 7, 0, 360);
				for (int i = 0; i < 8; i++) {
					const float a = i * 3.14159265f / 4;
					s.push_back({12 + 7 * std::cos(a), 12 + 7 * std::sin(a),
					             12 + 9.8f * std::cos(a), 12 + 9.8f * std::sin(a)});
				}
				break;
			case kClose: path({6, 6, 18, 18}); path({18, 6, 6, 18}); break;
			case kGlobe:
				arc(12, 12, 9, 0, 360);
				path({3, 12, 21, 12});
				path({12, 3, 8.5f, 7, 7.8f, 12, 8.5f, 17, 12, 21, 15.5f, 17, 16.2f, 12, 15.5f, 7, 12, 3});
				break;
			case kWifi:
				arc(12, 19, 1, 0, 360); arc(12, 19, 6, 225, 315); arc(12, 19, 11, 225, 315);
				break;
			case kMobile:
				path({8, 20, 8, 4}); path({3.5f, 8.5f, 8, 4, 12.5f, 8.5f}); path({16, 4, 16, 20}); path({11.5f, 15.5f, 16, 20, 20.5f, 15.5f});
				break;
			case kNet:
				arc(12, 5, 2.5f, 0, 360); arc(5, 19, 2.5f, 0, 360); arc(19, 19, 2.5f, 0, 360);
				path({12, 7.5f, 12, 12}); path({5, 16.5f, 5, 12, 19, 12, 19, 16.5f});
				break;
			case kPhoneLink:
				path({6, 2.5f, 18, 2.5f, 18, 21.5f, 6, 21.5f, 6, 2.5f});
				path({9, 9.5f, 15, 9.5f, 12.5f, 7}); path({15, 14.5f, 9, 14.5f, 11.5f, 17});
				break;
			case kRom:  // cloud with a down arrow
				arc(7, 13, 4.5f, 90, 270);
				arc(12, 10, 5.8f, 195, 345);
				arc(17, 13, 4.5f, 270, 450);
				path({7, 17.5f, 8, 17.5f}); path({16, 17.5f, 17, 17.5f});
				path({12, 11, 12, 21}); path({9, 18, 12, 21, 15, 18});
				break;
			default: break;
		}
		return s;
	}

	void Build(IconId id, int size) {
		size_ = size;
		runs_.clear();
		const std::vector<Seg> segs = Shape(id);
		const float k = size / 24.0f, half = std::max(1.5f, size / 22.0f);
		for (int y = 0; y < size; y++) {
			int start = 0, alpha = 0;
			for (int x = 0; x <= size; x++) {
				int now = 0;
				if (x < size) {
					float best = 1e9f;
					for (const Seg& g : segs) {
						const float ax = g.x0 * k, ay = g.y0 * k;
						const float bx = g.x1 * k - ax, by = g.y1 * k - ay;
						const float px = x + 0.5f - ax, py = y + 0.5f - ay;
						const float len = bx * bx + by * by;
						const float t = len > 0 ? std::max(0.0f, std::min(1.0f, (px * bx + py * by) / len)) : 0;
						best = std::min(best, std::hypot(px - t * bx, py - t * by));
					}
					now = static_cast<int>(std::max(0.0f, std::min(1.0f, half + 0.5f - best)) * 255) & 0xF0;
				}
				if (now != alpha) {
					if (alpha) runs_.push_back({static_cast<short>(start), static_cast<short>(y),
					                            static_cast<short>(x - start), static_cast<unsigned char>(alpha)});
					start = x;
					alpha = now;
				}
			}
		}
	}
};
}  // namespace foxdraw
