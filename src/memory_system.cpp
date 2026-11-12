#include "memory_system.h"

#include <sstream>

#include "errors.h"
#include "region_timing.h"

MemorySystem::MemorySystem(IoConfig cfg) : config(std::move(cfg)) {
  if (!config.nodes.empty()) throw LoadError("--system: node lines belong in a run's io file, not in --system");
  for (auto& [name, rc] : config.regions) {
    auto region = std::make_unique<MemoryRegion>(name);
    RegionTiming t = make_region_timing(name, rc, config);
    region->set_shared_timing(std::move(t.region));
    for (auto& [cache, model] : t.caches) caches[cache] = {name, std::move(model)};
    regions[name] = std::move(region);
  }
}

MemoryRegion* MemorySystem::region(const std::string& name) {
  auto it = regions.find(name);
  if (it == regions.end()) throw LoadError("region '" + name + "' is not declared in --system");
  return it->second.get();
}

IMemoryTimingModel* MemorySystem::cache(const std::string& name) {
  auto it = caches.find(name);
  if (it == caches.end()) throw LoadError("cache '" + name + "' is not declared in --system");
  return it->second.model.get();
}

void MemorySystem::tick(uint64_t cycle) {
  for (auto& [name, region] : regions)
    if (region->shared_timing()) region->shared_timing()->tick(cycle);
  for (auto& [name, cache] : caches) cache.model->tick(cycle);
}

void MemorySystem::describe(std::ostream& out) const {
  for (auto& [name, region] : regions) {
    if (!region->shared_timing()) continue;
    std::ostringstream line;
    region->shared_timing()->describe(line);
    if (!line.str().empty()) out << "Memory region " << name << ": " << line.str() << "\n";
  }
  for (auto& [name, cache] : caches) {
    std::ostringstream line;
    cache.model->describe(line);
    out << "Memory cache " << name << " (region " << cache.region << "): " << line.str() << "\n";
  }
}
