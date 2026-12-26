#include "core/device_info.h"
#include <QGuiApplication>
#include <QSysInfo>
#include <algorithm>
#include <fstream>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/sysinfo.h>
#include <unistd.h>
#endif
#if defined(BD_HAVE_VULKAN)
#include <vulkan/vulkan.h>
#endif
namespace bd {
static std::string platformName() {
#ifdef _WIN32
    return "windows";
#else
    return "linux";
#endif
}
static long long totalRamMb() {
#ifdef _WIN32
    MEMORYSTATUSEX st; st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st)) return (long long)(st.ullTotalPhys / (1024 * 1024));
#else
    std::ifstream in("/proc/meminfo");
    std::string key; long long kb = 0; std::string unit;
    while (in >> key >> kb >> unit) {
        if (key == "MemTotal:") return kb / 1024;
        std::string line; std::getline(in, line);
    }
#endif
    return 0;
}
#if defined(BD_HAVE_VULKAN)
static void detectVulkanGpus(DeviceInfo& info) {
    VkApplicationInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "BatchDaddy Desktop";
    ai.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    ai.pEngineName = "llama.cpp";
    ai.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &ai;
    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ci, nullptr, &inst) != VK_SUCCESS || inst == VK_NULL_HANDLE) return;
    uint32_t count = 0;
    if (vkEnumeratePhysicalDevices(inst, &count, nullptr) == VK_SUCCESS && count > 0) {
        std::vector<VkPhysicalDevice> devs(count);
        if (vkEnumeratePhysicalDevices(inst, &count, devs.data()) == VK_SUCCESS) {
            for (auto dev : devs) {
                VkPhysicalDeviceProperties props{};
                vkGetPhysicalDeviceProperties(dev, &props);
                VkPhysicalDeviceMemoryProperties mem{};
                vkGetPhysicalDeviceMemoryProperties(dev, &mem);
                long long vram = 0;
                for (uint32_t i = 0; i < mem.memoryHeapCount; ++i) {
                    if (mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                        vram += (long long)(mem.memoryHeaps[i].size / (1024 * 1024));
                    }
                }
                GpuInfo g; g.name = props.deviceName; g.vram_mb = vram; g.backend = "vulkan";
                info.gpus.push_back(g);
            }
        }
    }
    vkDestroyInstance(inst, nullptr);
}
#endif
DeviceInfo detectDeviceInfo() {
    DeviceInfo d;
    d.platform = platformName();
    d.arch = QSysInfo::currentCpuArchitecture().toStdString();
    d.hostname = QSysInfo::machineHostName().toStdString();
    d.cores = (int)std::thread::hardware_concurrency();
    if (d.cores <= 0) d.cores = 4;
    d.ram_mb = totalRamMb();
    d.backends = {"cpu"};
#if defined(BD_HAVE_VULKAN)
    detectVulkanGpus(d);
    if (!d.gpus.empty()) d.backends.push_back("vulkan");
#endif
#if defined(BD_HAVE_CUDA)
    d.backends.push_back("cuda");
#endif
    return d;
}
nlohmann::json DeviceInfo::hardwareJson() const {
    nlohmann::json gpusJ = nlohmann::json::array();
    for (const auto& g : gpus) gpusJ.push_back({{"name", g.name}, {"vram_mb", g.vram_mb}, {"backend", g.backend}});
    return {
        {"platform", platform}, {"arch", arch}, {"hostname", hostname}, {"cpu_cores", cores},
        {"ram_mb", ram_mb}, {"gpus", gpusJ}, {"backends", backends}, {"app_version", BD_APP_VERSION}
    };
}
std::string DeviceInfo::bestGpuName() const {
    if (gpus.empty()) return "";
    return gpus.front().name;
}
}
