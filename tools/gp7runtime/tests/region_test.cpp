// Unit test for tools/mp7_region.{hpp,cpp}.
#include "mp7_region.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                         \
      ++g_failures;                                                                                \
    }                                                                                              \
  } while (0)

} // namespace

int main() {
  // Default active region is USA Rev 1.
  CHECK(std::string_view(mp7::ActiveRegion().id) == "GP7E01");
  CHECK(mp7::ActiveRegion().revision == 1);
  CHECK(!mp7::ActiveRegion().pal);
  CHECK(mp7::ActiveRegion().mic.block_size == 104);
  CHECK(mp7::ActiveRegion().core.idle_pc == 0x800A5248u);
  CHECK(mp7::ActiveRegion().card.slot == 0x802BA4B0u);

  // Lookup by (id, revision) and rejection of unsupported revisions.
  const mp7::Region *usa = mp7::FindRegion("GP7E01", 1);
  const mp7::Region *eu = mp7::FindRegion("GP7P01", 0);
  const mp7::Region *jp = mp7::FindRegion("GP7J01", 0);
  CHECK(usa != nullptr);
  CHECK(eu != nullptr);
  CHECK(jp != nullptr);
  CHECK(mp7::FindRegion("GP7E01", 0) == nullptr);
  CHECK(mp7::FindRegion("GP7P01", 1) == nullptr);
  CHECK(mp7::FindRegion("GP7J01", 1) == nullptr);
  CHECK(mp7::FindRegion("XXXX01", 0) == nullptr);
  CHECK(mp7::FindRegionById("GP7P01") == eu);
  CHECK(mp7::FindRegionById("GP7J01") == jp);

  // Europe specifics
  if (eu) {
    CHECK(std::string_view(eu->name) == "Europe");
    CHECK(std::string_view(eu->save_folder) == "EUR");
    CHECK(std::string_view(eu->game_code) == "GP7P");
    CHECK(eu->pal);
    CHECK(eu->boot.default_tv_mode == 1u);
    CHECK(eu->boot.gpr1 == 0x815EDCA8u);
    CHECK(eu->mic.block_size == 108u);
    CHECK(eu->core.idle_pc == 0x800AA194u);
    mp7::SetActiveRegion(*eu);
    CHECK(std::string_view(mp7::ActiveRegion().id) == "GP7P01");
  }

  // Japan specifics
  if (jp) {
    CHECK(std::string_view(jp->name) == "Japan");
    CHECK(std::string_view(jp->save_folder) == "JAP");
    CHECK(std::string_view(jp->game_code) == "GP7J");
    CHECK(!jp->pal);
    CHECK(jp->boot.default_tv_mode == 0u);
    CHECK(jp->boot.gpr1 == 0x81566550u);
    CHECK(jp->mic.block_size == 108u);
    CHECK(jp->core.idle_pc == 0x800A57D4u);
    mp7::SetActiveRegion(*jp);
    CHECK(std::string_view(mp7::ActiveRegion().id) == "GP7J01");
  }

  if (usa)
    mp7::SetActiveRegion(*usa);
  CHECK(std::string_view(mp7::ActiveRegion().id) == "GP7E01");

  if (g_failures) {
    std::fprintf(stderr, "FAIL: region_test (%d failure(s))\n", g_failures);
    return 1;
  }
  std::printf("PASS: region_test\n");
  return 0;
}
