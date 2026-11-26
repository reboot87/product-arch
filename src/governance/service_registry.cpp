#include "engine/service_registry.h"

namespace engine {

ServiceRegistry::ServiceRegistry() {}

ServiceRegistry::~ServiceRegistry() {}

bool ServiceRegistry::registerService(const ServiceInstance& instance) {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    ServiceInstance& stored = services_[instance.id];
    stored = instance;
    stored.last_heartbeat = std::chrono::steady_clock::now();
    stored.healthy = true;
    return true;
}

bool ServiceRegistry::deregisterService(const std::string& id) {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    return services_.erase(id) > 0;
}

std::vector<ServiceInstance> ServiceRegistry::discoverService(const std::string& name) {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    std::vector<ServiceInstance> matches;
    for (std::map<std::string, ServiceInstance>::const_iterator it = services_.begin();
         it != services_.end(); ++it) {
        if (it->second.name == name) {
            matches.push_back(it->second);
        }
    }
    return matches;
}

void ServiceRegistry::heartbeat(const std::string& id) {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    std::map<std::string, ServiceInstance>::iterator it = services_.find(id);
    if (it != services_.end()) {
        it->second.last_heartbeat = std::chrono::steady_clock::now();
        it->second.healthy = true;
    }
}

std::vector<ServiceInstance> ServiceRegistry::getHealthyServices(const std::string& name) {
    std::lock_guard<std::mutex> lock(registry_mutex_);
    std::vector<ServiceInstance> matches;
    const std::chrono::seconds stale_after(30);
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    for (std::map<std::string, ServiceInstance>::iterator it = services_.begin();
         it != services_.end(); ++it) {
        ServiceInstance& instance = it->second;
        if (instance.name != name) {
            continue;
        }
        if (now - instance.last_heartbeat > stale_after) {
            instance.healthy = false;
            continue;
        }
        if (instance.healthy) {
            matches.push_back(instance);
        }
    }
    return matches;
}

}  // namespace engine