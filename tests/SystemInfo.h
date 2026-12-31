#pragma once

// Everything about this computer that can change how fast it draws, or what it draws. Only for Benchmarks.cpp

#if JUCE_MAC
#    include <IOKit/ps/IOPowerSources.h>
#    include <sys/sysctl.h>
#elif JUCE_IOS
#    include <sys/sysctl.h>
#elif JUCE_LINUX
#    include <sys/utsname.h>
#endif

namespace {
struct SystemInfo {
    void add(String const& name, StringArray values)
    {
        values.trim();
        values.removeEmptyStrings();
        if (!values.isEmpty())
            entries.emplace_back(name, values.joinIntoString(", "));
    }

    void print() const
    {
        for (auto const& [name, value] : entries)
            std::cout << std::left << std::setw(20) << name << (value.length() > 400 ? value.substring(0, 400) + "... (all of it is in the saved results)" : value) << '\n';
        std::cout << std::flush;
    }

    var toJSON() const
    {
        auto* const object = new DynamicObject();
        for (auto const& [name, value] : entries)
            object->setProperty(name, object->hasProperty(name) ? object->getProperty(name).toString() + "; " + value : value);
        return object;
    }

    std::vector<std::pair<String, String>> entries;
};

#if JUCE_MAC || JUCE_IOS
String getSysctl(char const* name)
{
    char text[256] {};
    auto size = sizeof(text) - 1;
    return sysctlbyname(name, text, &size, nullptr, 0) == 0 ? String::fromUTF8(text) : String();
}

char const* getTemperature()
{
    char const* const states[] = { "normal", "fair", "serious", "critical" };
    return states[jlimit(0, 3, static_cast<int>([NSProcessInfo processInfo].thermalState))];
}
#endif

#if JUCE_MAC
void addPlatformInfo(SystemInfo& info)
{
    int isTranslated = 0;
    auto size = sizeof(isTranslated);
    sysctlbyname("sysctl.proc_translated", &isTranslated, &size, nullptr, 0);
    info.add("Computer", { getSysctl("hw.model") });
    info.add("System", { "macOS " + getSysctl("kern.osproductversion"), "build " + getSysctl("kern.osversion"), "Darwin " + getSysctl("kern.osrelease"), isTranslated ? "translated by Rosetta" : "" });

    auto const powerInfo = IOPSCopyPowerSourcesInfo();
    auto* const process = [NSProcessInfo processInfo];
    auto isLowPower = false;
    if (@available(macOS 12.0, *))
        isLowPower = process.lowPowerModeEnabled;
    info.add("Power", { powerInfo ? String::fromCFString(IOPSGetProvidingPowerSourceType(powerInfo)) : String(), isLowPower ? "low power mode" : "", String("temperature: ") + getTemperature() });
    if (powerInfo)
        CFRelease(powerInfo);

    auto* const devices = MTLCopyAllDevices();
    for (id<MTLDevice> device in devices) {
        StringArray families;
        if (@available(macOS 10.15, *)) {
            std::pair<int, char const*> const all[] = { { 2001, "Mac1" }, { 2002, "Mac2" }, { 1007, "Apple7" }, { 1008, "Apple8" }, { 1009, "Apple9" }, { 5001, "Metal3" }, { 5002, "Metal4" } };
            for (auto const& [family, name] : all)
                if ([device supportsFamily:static_cast<MTLGPUFamily>(family)])
                    families.add(name);
        }
        info.add("GPU", { String::fromUTF8(device.name.UTF8String), device.isLowPower ? "integrated" : "", device.isRemovable ? "external" : "", device.isHeadless ? "no display" : "", device.hasUnifiedMemory ? "shared memory" : "own memory", String(static_cast<int64>(device.recommendedMaxWorkingSetSize >> 20)) + " MB", "families " + families.joinIntoString(" ") });
    }
    [devices release];
}
#elif JUCE_IOS
void addPlatformInfo(SystemInfo& info)
{
    auto* const device = [UIDevice currentDevice];
    device.batteryMonitoringEnabled = YES;
    info.add("Computer", { getSysctl("hw.machine") });
    info.add("System", { "iOS " + String::fromUTF8(device.systemVersion.UTF8String), "build " + getSysctl("kern.osversion"), "Darwin " + getSysctl("kern.osrelease") });
    info.add("Power", { device.batteryState == UIDeviceBatteryStateUnplugged ? "on battery" : "plugged in", [NSProcessInfo processInfo].lowPowerModeEnabled ? "low power mode" : "", String("temperature: ") + getTemperature() });
    info.add("GPU", { String::fromUTF8(getMetalDevice().name.UTF8String) });
}
#elif JUCE_WINDOWS
void addPlatformInfo(SystemInfo& info)
{
    auto const get = [](String const& path) { return WindowsRegistry::getValue("HKEY_LOCAL_MACHINE\\" + path); };
    String const bios = "HARDWARE\\DESCRIPTION\\System\\BIOS\\", version = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\";
    info.add("Computer", { get(bios + "SystemManufacturer"), get(bios + "SystemProductName") });
    info.add("System", { SystemStats::getOperatingSystemName(), get(version + "DisplayVersion"), "build " + get(version + "CurrentBuild") + "." + get(version + "UBR") });

    SYSTEM_POWER_STATUS power {};
    if (GetSystemPowerStatus(&power))
        info.add("Power", { power.ACLineStatus == 1 ? "plugged in" : power.ACLineStatus == 0 ? "on battery" : "", power.SystemStatusFlag == 1 ? "battery saver" : "" });

    for (int i = 0; i < 10; i++) {
        auto const path = "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\" + String(i).paddedLeft('0', 4) + "\\";
        if (auto const name = get(path + "DriverDesc"); name.isNotEmpty())
            info.add("GPU", { name, "driver " + get(path + "DriverVersion"), get(path + "DriverDate") });
    }
    auto const scheduling = get("SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers\\HwSchMode");
    info.add("GPU scheduling", { scheduling == "2" ? "by the hardware" : scheduling == "1" ? "by Windows" : "" });
}
#elif JUCE_LINUX
String readLine(String const& path)
{
    return File(path).loadFileAsString().upToFirstOccurrenceOf("\n", false, false);
}

void addPlatformInfo(SystemInfo& info)
{
    String const dmi = "/sys/class/dmi/id/", frequency = "/sys/devices/system/cpu/cpu0/cpufreq/";
    info.add("Computer", { readLine(dmi + "sys_vendor"), readLine(dmi + "product_name"), readLine(dmi + "product_version"), readLine("/proc/device-tree/model") });

    auto const release = StringArray::fromLines(File("/etc/os-release").loadFileAsString());
    String name = SystemStats::getOperatingSystemName();
    for (auto const& line : release)
        if (line.startsWith("PRETTY_NAME="))
            name = line.fromFirstOccurrenceOf("=", false, false).unquoted();
    utsname kernel {};
    uname(&kernel);
    info.add("System", { name, String(kernel.sysname) + " " + String(kernel.release), SystemStats::getEnvironmentVariable("XDG_CURRENT_DESKTOP", {}), SystemStats::getEnvironmentVariable("XDG_SESSION_TYPE", {}) });

    StringArray power;
    for (auto const& supply : File("/sys/class/power_supply").findChildFiles(File::findDirectories, false)) {
        auto const path = supply.getFullPathName() + "/";
        if (readLine(path + "type") == "Mains")
            power.add(readLine(path + "online") == "1" ? "plugged in" : "on battery");
        else if (readLine(path + "type") == "Battery")
            power.add("battery " + readLine(path + "status").toLowerCase());
    }
    info.add("Power", power);
    auto const governor = readLine(frequency + "scaling_governor");
    info.add("CPU clock", { governor.isNotEmpty() ? readLine(frequency + "scaling_driver") + " " + governor : "", readLine(frequency + "energy_performance_preference") });

    for (int i = 0; i < 4; i++) {
        auto const card = "/sys/class/drm/card" + String(i) + "/";
        StringArray values;
        for (auto const& line : StringArray::fromLines(File(card + "device/uevent").loadFileAsString()))
            if (line.startsWith("DRIVER=") || line.startsWith("PCI_ID="))
                values.add(line.replace("DRIVER=", "driver ").replace("PCI_ID=", "id "));
        if (auto const clock = readLine(card + "gt_max_freq_mhz"); clock.isNotEmpty())
            values.add("up to " + clock + " MHz");
        info.add("GPU", values);
    }
    info.add("NVIDIA driver", { readLine("/proc/driver/nvidia/version") });
}
#endif

SystemInfo getSystemInfo()
{
    SystemInfo info;
#if JUCE_DEBUG
    String const build = "debug";
#else
    String const build = "release";
#endif
#if JUCE_ARM
    String const architecture = "ARM";
#else
    String const architecture = "x86";
#endif
#if defined(__clang__)
    String const compiler = "Clang " __clang_version__;
#elif defined(__GNUC__)
    String const compiler = "GCC " __VERSION__;
#elif defined(_MSC_FULL_VER)
    String const compiler = "MSVC " + String(_MSC_FULL_VER);
#else
    String const compiler;
#endif
    info.add("Vezel", { VEZEL_BENCHMARK_VERSION, SystemStats::getJUCEVersion(), compiler, architecture + String(sizeof(void*) == 8 ? " 64-bit" : " 32-bit"), build });
    info.add("Time", { Time::getCurrentTime().toISO8601(true) });

    StringArray features;
    for (auto const& [name, isThere] : { std::pair("SSE4.1", SystemStats::hasSSE41()), std::pair("AVX", SystemStats::hasAVX()), std::pair("AVX2", SystemStats::hasAVX2()), std::pair("FMA3", SystemStats::hasFMA3()), std::pair("AVX512F", SystemStats::hasAVX512F()), std::pair("Neon", SystemStats::hasNeon()) })
        if (isThere)
            features.add(name);
    info.add("CPU", { SystemStats::getCpuModel(), String(SystemStats::getNumPhysicalCpus()) + " cores, " + String(SystemStats::getNumCpus()) + " threads", String(SystemStats::getCpuSpeedInMegahertz()) + " MHz", features.joinIntoString(" ") });
    info.add("Memory", { String(SystemStats::getMemorySizeInMegabytes()) + " MB" });
    addPlatformInfo(info);
    for (auto const& display : Desktop::getInstance().getDisplays().displays)
        info.add("Display", { String(display.physicalBounds.getWidth()) + "x" + String(display.physicalBounds.getHeight()), "scale " + String(display.scale), display.verticalFrequencyHz ? String(*display.verticalFrequencyHz, 1) + " Hz" : String(), display.isMain ? "main" : "" });
    return info;
}

#if VEZEL_GL
// Needs an active context
void addOpenGLInfo(SystemInfo& info)
{
    auto const getText = [](GLenum const name) { return String::fromUTF8(reinterpret_cast<char const*>(glGetString(name))); };
    auto const getNumber = [](GLenum const name) {
        GLint value = 0;
        glGetIntegerv(name, &value);
        return value;
    };
    info.add("OpenGL", { getText(GL_VENDOR), getText(GL_RENDERER) });
    info.add("OpenGL driver", { getText(GL_VERSION), "GLSL " + getText(GL_SHADING_LANGUAGE_VERSION) });

    StringArray limits { "texture size " + String(getNumber(GL_MAX_TEXTURE_SIZE)), "uniform block " + String(getNumber(GL_MAX_UNIFORM_BLOCK_SIZE)) };
#    if !JUCE_OPENGL_ES
    GLint timerBits = 0;
    if (glGetQueryiv)
        glGetQueryiv(GL_TIME_ELAPSED, GL_QUERY_COUNTER_BITS, &timerBits);
    limits.add("buffer texture " + String(getNumber(GL_MAX_TEXTURE_BUFFER_SIZE)));
    limits.add(timerBits > 0 ? "timer with " + String(timerBits) + " bits" : String("no timer, so the GPU times are how long it took to wait"));
#    endif
    if (OpenGLHelpers::isExtensionSupported("GL_NVX_gpu_memory_info"))
        limits.add(String(getNumber(0x9048) / 1024) + " MB of memory");
    while (glGetError() != GL_NO_ERROR) { }
    info.add("OpenGL limits", limits);

    StringArray extensions;
    for (int i = 0, n = getNumber(GL_NUM_EXTENSIONS); i < n; i++)
        extensions.add(String::fromUTF8(reinterpret_cast<char const*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)))));
    info.add("OpenGL extensions", { extensions.joinIntoString(" ") });
}
#endif
}
