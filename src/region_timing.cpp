#include "region_timing.h"

#include "line_timing_model.h"
#include "link_arbiter.h"
#include "ramulator_timing_model.h"
#include "spm_timing_model.h"

namespace {

std::unique_ptr<IMemoryTimingModel> coalesce(std::unique_ptr<IMemoryTimingModel> inner,
                                             const std::optional<LineTimingConfig>& lines) {
  if (!lines) return inner;
  return std::make_unique<LineTimingModel>(std::move(inner), *lines);
}

}  // namespace

RegionTiming make_region_timing(const std::string& name, const RegionConfig& rc, const IoConfig& io_config) {
  RegionTiming t;
  if (rc.timing == RegionConfig::Timing::Spm) {
    t.region = std::make_unique<SpmTimingModel>(rc.spm);
    return t;
  }
  if (rc.timing != RegionConfig::Timing::Ramulator) return t;
  auto backend = make_ramulator_timing_model({name, rc.ramulator_config_path, rc.clock_ns});
  std::vector<std::string> caches;
  for (const auto& c : io_config.cache_order)
    if (io_config.caches.at(c).region == name) caches.push_back(c);
  if (caches.empty()) {
    t.region = coalesce(std::move(backend), rc.lines);
    return t;
  }
  auto arbiter = std::make_shared<LinkArbiter>(std::move(backend));
  t.region = coalesce(std::make_unique<LinkPort>(arbiter, LinkConfig{1, 0, 16}, /*describe_backend=*/true), rc.lines);
  for (const auto& c : caches) {
    const CacheConfig& cc = io_config.caches.at(c);
    t.caches.emplace_back(c, coalesce(std::make_unique<LinkPort>(arbiter, cc.link), cc.lines));
  }
  return t;
}
