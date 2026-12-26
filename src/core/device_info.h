#pragma once
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
namespace bd {
struct GpuInfo {
    std::string name;
    long long vram_mb = 0;
    std::string backend = "vulkan";
};
struct DeviceInfo {
    std::string platform;   // linux | windows
    std::string arch;
    std::string hostname;
    int cores = 0;
    long long ram_mb = 0;
    std::vector<GpuInfo> gpus;
    std::vector<std::string> backends; // cpu, vulkan, cuda (compiled)
    nlohmann::json hardwareJson() const;
    std::string bestGpuName() const;
};
DeviceInfo detectDeviceInfo();
}
