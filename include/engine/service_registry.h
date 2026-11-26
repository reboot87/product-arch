#pragma once

#include <string>
#include <map>
#include <vector>
#include <atomic>
#include <mutex>
#include <chrono>

namespace engine {

// 服务实例
struct ServiceInstance {
    std::string id;
    std::string name;
    std::string host;
    int port;
    std::map<std::string, std::string> metadata;
    std::chrono::steady_clock::time_point last_heartbeat;
    bool healthy;
};

// 服务注册中心
class ServiceRegistry {
public:
    ServiceRegistry();
    ~ServiceRegistry();

    // 注册服务
    bool registerService(const ServiceInstance& instance);

    // 注销服务
    bool deregisterService(const std::string& id);

    // 发现服务
    std::vector<ServiceInstance> discoverService(const std::string& name);

    // 心跳
    void heartbeat(const std::string& id);

    // 获取健康服务
    std::vector<ServiceInstance> getHealthyServices(const std::string& name);

private:
    std::map<std::string, ServiceInstance> services_;
    std::mutex registry_mutex_;
};

} // namespace engine