// Tray icon: pre-rendered drive bitmaps with a pure RGB status disc in the top-left corner.
#include "doctest.h"
#include "palette.hpp"
#include "tray_icon.hpp"

#include <cstdint>
#include <vector>

namespace p = hdmon::palette;
namespace tr = hdmon::tray;

namespace {

struct Case { const char* name; const char* hex; tr::Status status; };
const Case kCases[] = {
    {"OK", p::STATUS_OK, tr::Status::Ok},
    {"WARNING", p::STATUS_WARNING, tr::Status::Warning},
    {"CRITICAL", p::STATUS_CRITICAL, tr::Status::Critical},
    {"UNKNOWN", p::STATUS_UNKNOWN, tr::Status::Unknown},
};
const int kSizes[] = {16, 20, 24, 32, 48};

const std::uint8_t* pix(const std::vector<std::uint8_t>& b, int size, int x, int y) {
    return b.data() + (y * size + x) * 4;
}

std::vector<std::uint8_t> render(int size, const char* hex) {
    std::vector<std::uint8_t> buf(static_cast<size_t>(size) * size * 4, 0x7f);
    tr::render(buf.data(), size, p::to_rgb(hex));
    return buf;
}

// The disc centre is at ~31% of the icon width/height, inside the top-left corner.
int disc_centre(int size) { return size * 15 / 48; }

}  // namespace

TEST_CASE("tray: palette colours map to the matching status") {
    CHECK(tr::status_from_rgb(p::to_rgb(p::STATUS_OK)) == tr::Status::Ok);
    CHECK(tr::status_from_rgb(p::to_rgb(p::STATUS_WARNING)) == tr::Status::Warning);
    CHECK(tr::status_from_rgb(p::to_rgb(p::STATUS_CRITICAL)) == tr::Status::Critical);
    CHECK(tr::status_from_rgb(p::to_rgb(p::STATUS_UNKNOWN)) == tr::Status::Unknown);
    CHECK(tr::status_from_rgb(p::Rgb{1, 2, 3}) == tr::Status::Unknown);
}

TEST_CASE("tray: closest embedded size") {
    CHECK(tr::nearest_size(16) == 16);
    CHECK(tr::nearest_size(32) == 32);
    CHECK(tr::nearest_size(48) == 48);
    CHECK(tr::nearest_size(10) == 16);
    CHECK(tr::nearest_size(22) == 24);   // tie between 20 and 24 goes to the larger
    CHECK(tr::nearest_size(30) == 32);
    CHECK(tr::nearest_size(64) == 48);
    CHECK(tr::bitmap(tr::Status::Ok, 32) != nullptr);
    CHECK(tr::bitmap(tr::Status::Ok, 30) == nullptr);
}

TEST_CASE("tray: each status has its own bitmap at every embedded size") {
    for (int size : kSizes) {
        INFO("size=" << size);
        for (const Case& a : kCases)
            for (const Case& b : kCases)
                if (a.status != b.status)
                    CHECK(tr::bitmap(a.status, size) != tr::bitmap(b.status, size));
    }
}

TEST_CASE("tray: render picks the bitmap of the requested status") {
    for (int size : kSizes) {
        INFO("size=" << size);
        for (const Case& c : kCases) {
            INFO("status=" << c.name);
            const auto buf = render(size, c.hex);
            const std::uint8_t* want = tr::bitmap(c.status, size);
            REQUIRE(want != nullptr);
            CHECK(std::vector<std::uint8_t>(want, want + buf.size()) == buf);
        }
    }
}

TEST_CASE("tray: status disc in the top-left is exactly the palette colour and opaque") {
    for (int size : kSizes) {
        INFO("size=" << size);
        for (const Case& c : kCases) {
            INFO("status=" << c.name);
            const auto buf = render(size, c.hex);
            const p::Rgb want = p::to_rgb(c.hex);
            const int ctr = disc_centre(size);
            const std::uint8_t* d = pix(buf, size, ctr, ctr);
            CHECK(d[0] == want.r);
            CHECK(d[1] == want.g);
            CHECK(d[2] == want.b);
            CHECK(d[3] == 255);
        }
    }
}

TEST_CASE("tray: green / yellow / red discs are pure RGB (no tinting)") {
    const int ctr = disc_centre(32);
    auto px = [&](const char* hex) { return render(32, hex); };
    const auto g = px(p::STATUS_OK), y = px(p::STATUS_WARNING), r = px(p::STATUS_CRITICAL);
    CHECK(pix(g, 32, ctr, ctr)[0] == 0);   CHECK(pix(g, 32, ctr, ctr)[1] == 255); CHECK(pix(g, 32, ctr, ctr)[2] == 0);
    CHECK(pix(y, 32, ctr, ctr)[0] == 255); CHECK(pix(y, 32, ctr, ctr)[1] == 255); CHECK(pix(y, 32, ctr, ctr)[2] == 0);
    CHECK(pix(r, 32, ctr, ctr)[0] == 255); CHECK(pix(r, 32, ctr, ctr)[1] == 0);   CHECK(pix(r, 32, ctr, ctr)[2] == 0);
}

TEST_CASE("tray: true alpha channel (transparent corner, opaque drive, partial edges)") {
    for (int size : kSizes) {
        INFO("size=" << size);
        const auto buf = render(size, p::STATUS_OK);
        // Bottom-left corner is empty space around the drive.
        CHECK(pix(buf, size, 0, size - 1)[3] == 0);
        CHECK(pix(buf, size, size - 1, 0)[3] == 0);
        bool opaque = false, partial = false;
        for (size_t i = 3; i < buf.size(); i += 4) {
            if (buf[i] == 255) opaque = true;
            if (buf[i] > 0 && buf[i] < 255) partial = true;
        }
        CHECK(opaque);
        CHECK(partial);
    }
}

TEST_CASE("tray: statuses differ only around the top-left disc, the drive is never tinted") {
    for (int size : kSizes) {
        INFO("size=" << size);
        const auto g = render(size, p::STATUS_OK);
        const auto r = render(size, p::STATUS_CRITICAL);
        const int limit = size * 3 / 4;   // the disc and its outline end before 63% of the width
        int differing = 0;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                for (int c = 0; c < 4; ++c)
                    if (pix(g, size, x, y)[c] != pix(r, size, x, y)[c]) {
                        ++differing;
                        CHECK(x < limit);
                        CHECK(y < limit);
                        break;
                    }
        CHECK(differing > 0);
    }
}

TEST_CASE("tray: other sizes are resampled from the closest bitmap and keep the disc colour") {
    const int size = 28;   // between 24 and 32 -> resampled from 32
    const auto buf = render(size, p::STATUS_CRITICAL);
    const int ctr = disc_centre(size);
    const std::uint8_t* d = pix(buf, size, ctr, ctr);
    CHECK(d[0] == 255);
    CHECK(d[1] == 0);
    CHECK(d[2] == 0);
    CHECK(d[3] == 255);
}
