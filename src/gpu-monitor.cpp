// SPDX-License-Identifier: Apache-2.0

#include "gpu-monitor.h"

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <linux/perf_event.h>
#include <mutex>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace Pulse
{
namespace
{
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr auto DETAILED_INTERVAL = std::chrono::seconds(1);
constexpr auto USAGE_INTERVAL = std::chrono::seconds(2);
constexpr auto TEMPERATURE_INTERVAL = std::chrono::seconds(5);

std::string ReadLine(const fs::path& path)
{
  std::ifstream input(path);
  std::string value;
  std::getline(input, value);
  return value;
}

template<class T>
std::optional<T> ReadValue(const fs::path& path)
{
  std::ifstream input(path);
  T value{};
  return input >> value ? std::optional<T>(value) : std::nullopt;
}

std::vector<fs::path> Children(const fs::path& path)
{
  std::vector<fs::path> result;
  std::error_code error;
  for(fs::directory_iterator item(path, error), end; !error && item != end; item.increment(error))
  {
    result.push_back(item->path());
  }
  std::sort(result.begin(), result.end());
  return result;
}

std::string_view StripHexPrefix(std::string_view text)
{
  if(text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
  {
    text.remove_prefix(2);
  }
  return text;
}

bool EqualsIgnoreCase(std::string_view left, std::string_view right)
{
  return left.size() == right.size() &&
         std::equal(left.begin(), left.end(), right.begin(), [](unsigned char a, unsigned char b)
         {
           return std::tolower(a) == std::tolower(b);
         });
}

bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix)
{
  return text.size() >= prefix.size() && EqualsIgnoreCase(text.substr(0, prefix.size()), prefix);
}

std::string ReadPciDeviceName(const fs::path& device, std::string_view vendorPrefix, const char* fallback)
{
  const auto rawVendor = ReadLine(device / "vendor");
  const auto rawDevice = ReadLine(device / "device");
  const auto vendorId = StripHexPrefix(rawVendor);
  const auto deviceId = StripHexPrefix(rawDevice);
  if(vendorId.size() != 4 || deviceId.size() != 4)
  {
    return fallback;
  }

  for(const char* dbPath : {"/usr/share/misc/pci.ids", "/usr/share/hwdata/pci.ids", "/usr/share/pci.ids"})
  {
    std::ifstream db(dbPath);
    if(!db)
    {
      continue;
    }
    bool inVendor = false;
    std::string line;
    while(std::getline(db, line))
    {
      if(line.empty() || line[0] == '#')
      {
        continue;
      }
      if(line[0] != '\t')
      {
        if(inVendor)
        {
          break;
        }
        if(line.size() > 4 && (line[4] == ' ' || line[4] == '\t') &&
           EqualsIgnoreCase(std::string_view(line).substr(0, 4), vendorId))
        {
          inVendor = true;
        }
        continue;
      }
      if(!inVendor || line.size() <= 5 || line[1] == '\t' || (line[5] != ' ' && line[5] != '\t'))
      {
        continue;
      }
      if(!EqualsIgnoreCase(std::string_view(line).substr(1, 4), deviceId))
      {
        continue;
      }

      std::string_view model = std::string_view(line).substr(5);
      const auto first = model.find_first_not_of(" \t\r\n");
      if(first == std::string_view::npos)
      {
        break;
      }
      model = model.substr(first, model.find_last_not_of(" \t\r\n") - first + 1);
      const auto open = model.rfind('[');
      const auto close = open != std::string_view::npos ? model.find(']', open + 1) : std::string_view::npos;
      if(close != std::string_view::npos && close > open + 1)
      {
        model = model.substr(open + 1, close - open - 1);
      }
      if(!vendorPrefix.empty() && !StartsWithIgnoreCase(model, vendorPrefix))
      {
        return std::string(vendorPrefix) + " " + std::string(model);
      }
      return std::string(model);
    }
    break;
  }
  return fallback;
}

fs::path FindTemperatureInput(const fs::path& device, std::string_view driver)
{
  fs::path fallback;
  for(const auto& sensor : Children(device / "hwmon"))
  {
    const auto input = sensor / "temp1_input";
    std::error_code error;
    if(!fs::exists(input, error))
    {
      continue;
    }
    if(!driver.empty() && ReadLine(sensor / "name") == driver)
    {
      return input;
    }
    if(fallback.empty())
    {
      fallback = input;
    }
  }
  return fallback;
}

// Stable Linux UAPI from <drm/nouveau_drm.h>: DRM_IOWR(DRM_COMMAND_BASE + 0x00, drm_nouveau_getparam).
struct NouveauGetParam
{
  uint64_t param;
  uint64_t value;
};

constexpr unsigned long NOUVEAU_IOCTL_GETPARAM = _IOWR('d', 0x40, NouveauGetParam);
constexpr uint64_t NOUVEAU_GETPARAM_FB_SIZE = 8;
constexpr uint64_t NOUVEAU_GETPARAM_VRAM_USED = 19;

std::optional<uint64_t> QueryNouveauParam(int fd, uint64_t param)
{
  NouveauGetParam query{param, 0};
  if(ioctl(fd, NOUVEAU_IOCTL_GETPARAM, &query) == 0)
  {
    return query.value;
  }
  return std::nullopt;
}

int OpenDrmRenderNode(const fs::path& device)
{
  for(const auto& node : Children(device / "drm"))
  {
    const auto name = node.filename().string();
    if(name.compare(0, 7, "renderD") == 0)
    {
      const int fd = open((fs::path("/dev/dri") / name).c_str(), O_RDONLY | O_CLOEXEC);
      if(fd >= 0)
      {
        return fd;
      }
    }
  }
  return -1;
}

// The versioned NVML C ABI is loaded only on a machine providing the driver.
// Memory is the v1 structure used by nvmlDeviceGetMemoryInfo.
struct NvmlDevice;
struct NvmlUtilization
{
  unsigned int gpu, memory;
};
struct NvmlMemory
{
  unsigned long long total, free, used;
};

class Nvidia
{
public:
  Nvidia()
  {
    mLibrary = dlopen("libnvidia-ml.so.1", RTLD_LOCAL | RTLD_LAZY);
    if(!mLibrary)
    {
      return;
    }
    const auto init = Symbol<int (*)()>("nvmlInit_v2");
    mShutdown = Symbol<int (*)()>("nvmlShutdown");
    const auto count = Symbol<int (*)(unsigned*)>("nvmlDeviceGetCount_v2");
    const auto handle = Symbol<int (*)(unsigned, NvmlDevice**)>("nvmlDeviceGetHandleByIndex_v2");
    const auto name = Symbol<int (*)(NvmlDevice*, char*, unsigned)>("nvmlDeviceGetName");
    mUtilization = Symbol<decltype(mUtilization)>("nvmlDeviceGetUtilizationRates");
    mMemory = Symbol<decltype(mMemory)>("nvmlDeviceGetMemoryInfo");
    mTemperature = Symbol<decltype(mTemperature)>("nvmlDeviceGetTemperature");
    if(!init || !mShutdown || !count || !handle || init() != 0)
    {
      return;
    }
    mInitialized = true;
    unsigned devices = 0;
    if(count(&devices) != 0)
    {
      return;
    }
    for(unsigned index = 0; index < devices; ++index)
    {
      NvmlDevice* device = nullptr;
      if(handle(index, &device) == 0)
      {
        mDevice = device;
        char buffer[96]{};
        mName = name && name(device, buffer, sizeof(buffer)) == 0 ? buffer : "NVIDIA GPU";
        break;
      }
    }
  }

  ~Nvidia()
  {
    if(mInitialized)
    {
      mShutdown();
    }
    if(mLibrary)
    {
      dlclose(mLibrary);
    }
  }

  explicit operator bool() const
  {
    return mDevice != nullptr;
  }

  GpuSample Read(bool detailed)
  {
    GpuSample sample;
    sample.name = mName;
    NvmlUtilization utilization{};
    if(mUtilization && mUtilization(mDevice, &utilization) == 0 && utilization.gpu <= 100)
    {
      sample.usage = utilization.gpu / 100.0f;
    }
    if(!detailed)
    {
      return sample;
    }
    NvmlMemory memory{};
    if(mMemory && mMemory(mDevice, &memory) == 0 && memory.used <= memory.total)
    {
      sample.memory = {memory.total, memory.used};
    }
    const auto now = Clock::now();
    if(mTemperature && now >= mNextTemperature)
    {
      unsigned int temperature = 0;
      constexpr int gpuSensor = 0; // NVML_TEMPERATURE_GPU
      mLastTemperature = mTemperature(mDevice, gpuSensor, &temperature) == 0
        ? std::optional<float>(temperature) : std::nullopt;
      mNextTemperature = now + TEMPERATURE_INTERVAL;
    }
    sample.temperature = mLastTemperature;
    return sample;
  }

private:
  template<class Function>
  Function Symbol(const char* name)
  {
    return reinterpret_cast<Function>(dlsym(mLibrary, name));
  }

  void* mLibrary{nullptr};
  NvmlDevice* mDevice{nullptr};
  int (*mShutdown)(){nullptr};
  int (*mUtilization)(NvmlDevice*, NvmlUtilization*){nullptr};
  int (*mMemory)(NvmlDevice*, NvmlMemory*){nullptr};
  int (*mTemperature)(NvmlDevice*, int, unsigned int*){nullptr};
  std::string mName;
  std::optional<float> mLastTemperature;
  Clock::time_point mNextTemperature{};
  bool mInitialized{false};
};

class Reader
{
public:
  Reader()
  {
    if(mNvidia)
    {
      return;
    }

    struct Candidate
    {
      GpuSample sample;
      fs::path amdDevice;
      fs::path temperature;
      int intelFd{-1};
      int nouveauFd{-1};
      uint64_t nouveauVramTotal{0};
      int priority{-1};

      void Close()
      {
        if(intelFd >= 0)
        {
          close(intelFd);
          intelFd = -1;
        }
        if(nouveauFd >= 0)
        {
          close(nouveauFd);
          nouveauFd = -1;
        }
      }
    };

    Candidate best;
    for(const auto& card : Children("/sys/class/drm"))
    {
      const auto name = card.filename().string();
      if(name.compare(0, 4, "card") != 0 || name.size() == 4 || name.find_first_not_of("0123456789", 4) != std::string::npos)
      {
        continue;
      }
      const auto device = card / "device";
      const auto vendor = ReadLine(device / "vendor");
      std::error_code error;
      const auto driver = fs::read_symlink(device / "driver", error).filename().string();

      Candidate current;
      if(vendor == "0x1002" && driver == "amdgpu")
      {
        current.amdDevice = device;
        current.sample.activity = "GPU utilization";
        current.sample.name = ReadLine(device / "product_name");
        if(current.sample.name.empty())
        {
          current.sample.name = ReadPciDeviceName(device, "AMD", "AMD Radeon");
        }
        current.temperature = FindTemperatureInput(device, "amdgpu");
        current.priority = 4;
      }
      else if(vendor == "0x8086" && (driver == "i915" || driver == "xe"))
      {
        current.sample.activity = "Render engine";
        current.sample.name = ReadPciDeviceName(device, "Intel", "Intel graphics");
        current.temperature = FindTemperatureInput(device, driver);
        if(driver == "i915")
        {
          std::error_code resolveError;
          const auto address = fs::canonical(device, resolveError).filename().string();
          current.intelFd = OpenIntelCounter(address);
        }
        current.priority = current.intelFd >= 0 ? 3 : 1;
      }
      else if(vendor == "0x10de" && driver == "nouveau")
      {
        current.sample.activity = "GPU utilization";
        current.sample.name = ReadPciDeviceName(device, "NVIDIA", "NVIDIA GPU");
        current.temperature = FindTemperatureInput(device, "nouveau");
        const int fd = OpenDrmRenderNode(device);
        if(fd >= 0)
        {
          if(const auto total = QueryNouveauParam(fd, NOUVEAU_GETPARAM_FB_SIZE); total && *total > 0)
          {
            current.nouveauFd = fd;
            current.nouveauVramTotal = *total;
          }
          else
          {
            close(fd);
          }
        }
        current.priority = current.nouveauFd >= 0 ? 2 : 1;
      }
      else if(const auto genericName = ReadPciDeviceName(device, {}, ""); !genericName.empty())
      {
        current.sample.name = genericName;
        current.temperature = FindTemperatureInput(device, driver);
        current.priority = 0;
      }

      if(current.priority > best.priority)
      {
        best.Close();
        best = std::move(current);
        if(best.priority == 4)
        {
          break;
        }
      }
      else
      {
        current.Close();
      }
    }

    mSample = std::move(best.sample);
    mDevice = std::move(best.amdDevice);
    mTemperature = std::move(best.temperature);
    mIntel = best.intelFd;
    mNouveau = best.nouveauFd;
    mNouveauVramTotal = best.nouveauVramTotal;
  }

  ~Reader()
  {
    if(mIntel >= 0)
    {
      close(mIntel);
    }
    if(mNouveau >= 0)
    {
      close(mNouveau);
    }
  }

  GpuSample Read(bool detailed)
  {
    if(mNvidia)
    {
      return mNvidia.Read(detailed);
    }
    auto sample = mSample;
    if(!mDevice.empty())
    {
      const auto gpu = ReadValue<unsigned>(mDevice / "gpu_busy_percent");
      if(gpu && *gpu <= 100)
      {
        sample.usage = *gpu / 100.0f;
      }
    }
    else if(mIntel >= 0)
    {
      uint64_t busy = 0;
      const auto now = Clock::now();
      if(read(mIntel, &busy, sizeof(busy)) == sizeof(busy))
      {
        if(mPreviousBusy && busy >= *mPreviousBusy && now > mPreviousTime)
        {
          const auto elapsed = std::chrono::duration<double, std::nano>(now - mPreviousTime).count();
          sample.usage = static_cast<float>(std::clamp((busy - *mPreviousBusy) / elapsed, 0.0, 1.0));
        }
        mPreviousBusy = busy;
        mPreviousTime = now;
      }
      else
      {
        mPreviousBusy.reset();
      }
    }

    if(!detailed)
    {
      return sample;
    }

    if(!mDevice.empty())
    {
      const auto total = ReadValue<uint64_t>(mDevice / "mem_info_vram_total");
      const auto used = ReadValue<uint64_t>(mDevice / "mem_info_vram_used");
      if(total && used && *used <= *total)
      {
        sample.memory = {*total, *used};
      }
    }
    else if(mNouveau >= 0 && mNouveauVramTotal > 0)
    {
      const auto used = QueryNouveauParam(mNouveau, NOUVEAU_GETPARAM_VRAM_USED);
      if(used && *used <= mNouveauVramTotal)
      {
        sample.memory = {mNouveauVramTotal, *used};
      }
    }

    const auto now = Clock::now();
    if(!mTemperature.empty() && now >= mNextTemperature)
    {
      const auto temp = ReadValue<int>(mTemperature);
      mSample.temperature = temp ? std::optional<float>(*temp / 1000.0f) : std::nullopt;
      mNextTemperature = now + TEMPERATURE_INTERVAL;
    }
    sample.temperature = mSample.temperature;
    return sample;
  }

private:
  static int OpenIntelCounter(std::string address)
  {
    std::replace(address.begin(), address.end(), ':', '_');
    const fs::path sources = "/sys/bus/event_source/devices";
    for(const auto& path : {sources / ("i915_" + address), sources / "i915"})
    {
      auto event = ReadLine(path / "events/rcs0-busy");
      const auto type = ReadValue<unsigned>(path / "type");
      constexpr char prefix[] = "config=";
      if(!type || event.compare(0, sizeof(prefix) - 1, prefix) != 0)
      {
        continue;
      }
      const char* begin = event.c_str() + sizeof(prefix) - 1;
      char* end = nullptr;
      const auto config = std::strtoull(begin, &end, 0);
      if(end == begin || *end != '\0')
      {
        continue;
      }
      perf_event_attr attr{};
      attr.size = sizeof(attr);
      attr.type = *type;
      attr.config = config;
      const auto cpu = ReadValue<int>(path / "cpumask").value_or(0);
      const auto fd = syscall(SYS_perf_event_open, &attr, -1, cpu, -1, PERF_FLAG_FD_CLOEXEC);
      if(fd >= 0)
      {
        return static_cast<int>(fd);
      }
    }
    return -1;
  }

  Nvidia mNvidia;
  GpuSample mSample;
  fs::path mDevice, mTemperature;
  int mIntel{-1}, mNouveau{-1};
  uint64_t mNouveauVramTotal{0};
  std::optional<uint64_t> mPreviousBusy;
  Clock::time_point mPreviousTime{}, mNextTemperature{};
};
} // namespace

struct GpuMonitor::Impl
{
  void Run()
  {
    std::unique_lock lock(mutex);
    while(!stopping)
    {
      changed.wait(lock, [this] { return mode != Mode::Stopped || stopping; });
      if(stopping)
      {
        break;
      }
      const auto session = generation;
      const bool detailed = mode == Mode::Detailed;
      const auto interval = detailed ? DETAILED_INTERVAL : USAGE_INTERVAL;
      lock.unlock();
      {
        Reader reader;
        lock.lock();
        const auto interrupted = [&] { return stopping || generation != session; };
        while(!interrupted())
        {
          const auto next = Clock::now() + interval;
          lock.unlock();
          auto sample = reader.Read(detailed);
          lock.lock();
          if(!interrupted())
          {
            pending = std::move(sample);
            changed.wait_until(lock, next, interrupted);
          }
        }
        lock.unlock();
      }
      lock.lock();
    }
  }

  std::mutex mutex;
  std::condition_variable changed;
  std::thread worker;
  std::optional<GpuSample> pending;
  Mode mode{Mode::Stopped};
  unsigned generation{0};
  bool stopping{false};
};

GpuMonitor::GpuMonitor()
: mImpl(std::make_unique<Impl>())
{
}

GpuMonitor::~GpuMonitor()
{
  {
    std::lock_guard lock(mImpl->mutex);
    mImpl->stopping = true;
  }
  mImpl->changed.notify_one();
  if(mImpl->worker.joinable())
  {
    mImpl->worker.join();
  }
}

void GpuMonitor::SetMode(Mode mode)
{
  {
    std::lock_guard lock(mImpl->mutex);
    if(mImpl->mode == mode)
    {
      return;
    }
    mImpl->mode = mode;
    mImpl->pending.reset();
    ++mImpl->generation;
    if(mode != Mode::Stopped && !mImpl->worker.joinable())
    {
      mImpl->worker = std::thread([impl = mImpl.get()] { impl->Run(); });
    }
  }
  mImpl->changed.notify_one();
}

std::optional<GpuSample> GpuMonitor::TakeSample()
{
  std::lock_guard lock(mImpl->mutex);
  return std::exchange(mImpl->pending, std::nullopt);
}
} // namespace Pulse
