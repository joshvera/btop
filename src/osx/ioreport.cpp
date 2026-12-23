/* Copyright 2021 Aristocratos (jakob@qvantnet.com)

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at

       http://www.apache.org/licenses/LICENSE-2.0

   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.

indent = tab
tab-size = 4
*/

/* IOReport CPU Frequency and Power Monitoring for Apple Silicon

Provides sudoless CPU frequency and power monitoring via Apple's IOReport framework.
Library: /usr/lib/libIOReport.dylib

We use the ECPM/PCPM/PCPM1/... channels from "CPU Stats" -> "CPU Complex Performance States"
to get cluster-level frequency data. Frequency tables are read from the pmgr device
(voltage-states1-sram for E-CPU, voltage-states5-sram for P-CPU).

State names follow "VxPy" pattern where x is voltage level. We parse x and map to
frequency table index. The mapping is dynamic to handle variations across chip models.

Frequency calculation: weighted average of (residency × frequency) for each state.

Power comes from energy counters. The "Energy Model" group has them on every macOS, but since
macOS 27 its CPU and ANE counters can freeze at 0 and catch up in a single sample. The AppleCLPC
driver has working ones that aren't listed, so their channels are built by hand, as in macmon
(https://github.com/vladkens/macmon, MIT, see clpc.hpp).

*/

#include "ioreport.hpp"
#include "clpc.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <sys/sysctl.h>
#include <dlfcn.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>
#include <string>
#include <utility>

#if __MAC_OS_X_VERSION_MIN_REQUIRED < 120000
#define kIOMainPortDefault kIOMasterPortDefault
#endif

// IOReport types
struct IOReportSubscription;
typedef struct IOReportSubscription* IOReportSubscriptionRef;
typedef CFDictionaryRef IOReportSampleRef;

// IOReport function pointers (loaded dynamically from libIOReport.dylib)
static CFMutableDictionaryRef (*IOReportCopyChannelsInGroup)(CFStringRef, CFStringRef, uint64_t, uint64_t, uint64_t) = nullptr;
static IOReportSubscriptionRef (*IOReportCreateSubscription)(void*, CFMutableDictionaryRef, CFMutableDictionaryRef*, uint64_t, CFTypeRef) = nullptr;
static CFDictionaryRef (*IOReportCreateSamples)(IOReportSubscriptionRef, CFMutableDictionaryRef, CFTypeRef) = nullptr;
static CFDictionaryRef (*IOReportCreateSamplesDelta)(CFDictionaryRef, CFDictionaryRef, CFTypeRef) = nullptr;
static CFStringRef (*IOReportChannelGetChannelName)(IOReportSampleRef) = nullptr;
static int32_t (*IOReportStateGetCount)(IOReportSampleRef) = nullptr;
static int64_t (*IOReportStateGetResidency)(IOReportSampleRef, int32_t) = nullptr;
static CFStringRef (*IOReportStateGetNameForIndex)(IOReportSampleRef, int32_t) = nullptr;
static int (*IOReportChannelGetFormat)(IOReportSampleRef) = nullptr;
static CFStringRef (*IOReportChannelGetGroup)(IOReportSampleRef) = nullptr;
static CFStringRef (*IOReportChannelGetUnitLabel)(IOReportSampleRef) = nullptr;
static int64_t (*IOReportSimpleGetIntegerValue)(IOReportSampleRef, int32_t) = nullptr;

// IOReport format types
enum {
	kIOReportFormatState = 2
};

namespace {
	// Mutex protecting all module state (thread safety for concurrent access)
	std::mutex g_mutex;

	// Module state
	bool g_initialized = false;
	bool g_available = false;
	void* g_iokit_handle = nullptr;
	IOReportSubscriptionRef g_subscription = nullptr;
	CFMutableDictionaryRef g_channels = nullptr;
	// g_sub_channels is an out-parameter from IOReportCreateSubscription.
	// Based on observed behavior (similar to powermetrics), caller owns this reference.
	CFMutableDictionaryRef g_sub_channels = nullptr;

	// Frequency tables from pmgr
	std::vector<uint32_t> g_ecpu_freqs;
	std::vector<uint32_t> g_pcpu_freqs;

	// Last sample for delta calculation
	CFDictionaryRef g_last_sample = nullptr;
	std::chrono::steady_clock::time_point g_last_sample_time;

	int g_os_major = 0;

	// Helper to convert CFString to std::string
	std::string cfstring_to_string(CFStringRef str) {
		if (str == nullptr) return "";
		const char* cstr = CFStringGetCStringPtr(str, kCFStringEncodingUTF8);
		if (cstr != nullptr) return std::string(cstr);

		CFIndex length = CFStringGetLength(str);
		CFIndex max_size = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
		std::vector<char> buffer(max_size);
		if (CFStringGetCString(str, buffer.data(), max_size, kCFStringEncodingUTF8)) {
			return std::string(buffer.data());
		}
		return "";
	}

	// Parse frequency data from voltage-states property
	void parse_freq_data(CFDataRef data, std::vector<uint32_t>& freqs, uint32_t scale) {
		if (data == nullptr) return;
		CFIndex len = CFDataGetLength(data);
		const uint8_t* bytes = CFDataGetBytePtr(data);
		int total_entries = static_cast<int>(len / 8);

		freqs.clear();
		freqs.reserve(total_entries);
		for (int i = 0; i < total_entries; i++) {
			uint32_t freq = 0;
			memcpy(&freq, bytes + (i * 8), 4);
			uint32_t freq_mhz = freq / scale;
			// Keep zero entries to preserve voltage state index mapping.
			freqs.push_back(freq_mhz);
		}
	}

	// RAII wrapper for IOObjectRelease
	struct ScopedIOObject {
		io_object_t obj;
		ScopedIOObject(io_object_t o) : obj(o) {}
		~ScopedIOObject() { if (obj) IOObjectRelease(obj); }
		ScopedIOObject(const ScopedIOObject&) = delete;
		ScopedIOObject& operator=(const ScopedIOObject&) = delete;
	};

	// RAII wrapper for CFRelease
	struct ScopedCFType {
		CFTypeRef obj;
		ScopedCFType(CFTypeRef o) : obj(o) {}
		~ScopedCFType() { if (obj) CFRelease(obj); }
		ScopedCFType(const ScopedCFType&) = delete;
		ScopedCFType& operator=(const ScopedCFType&) = delete;
		void release() { obj = nullptr; } // Stop managing the object (if ownership transferred)
	};

	// Load CPU frequency tables from pmgr device
	bool load_cpu_frequencies() {
		io_iterator_t iterator = 0;
		io_object_t entry = 0;

		CFMutableDictionaryRef matching = IOServiceMatching("AppleARMIODevice");
		if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iterator) != kIOReturnSuccess) {
			return false;
		}
		ScopedIOObject scoped_iter(iterator);

		bool found = false;
		constexpr uint32_t M4_FREQ_THRESHOLD_HZ = 10'000'000;

		while ((entry = IOIteratorNext(iterator)) != 0) {
			ScopedIOObject scoped_entry(entry);
			io_name_t name = {};
			if (IORegistryEntryGetName(entry, name) != kIOReturnSuccess) {
				continue;
			}

			if (strcmp(name, "pmgr") == 0) {
				CFMutableDictionaryRef properties = nullptr;
				if (IORegistryEntryCreateCFProperties(entry, &properties, kCFAllocatorDefault, 0) == kIOReturnSuccess) {
					ScopedCFType scoped_props(properties);
					// Determine scale based on chip (M4+ uses KHz, earlier uses MHz)
					// We'll try to detect by checking frequency magnitudes
					uint32_t scale = 1000000; // Default to MHz (pre-M4)

					CFDataRef e_data = (CFDataRef)CFDictionaryGetValue(properties, CFSTR("voltage-states1-sram"));
					CFDataRef p_data = (CFDataRef)CFDictionaryGetValue(properties, CFSTR("voltage-states5-sram"));

					// Check if this is M4+ by examining raw frequency values
					if (e_data != nullptr) {
						CFIndex len = CFDataGetLength(e_data);
						if (len >= 8) {
							const uint8_t* bytes = CFDataGetBytePtr(e_data);
							uint32_t first_freq = 0;
							memcpy(&first_freq, bytes, 4);
							// M4+ uses KHz (values like 912000 for 912 MHz)
							// M1-M3 uses Hz (values like 600000000 for 600 MHz)
							if (first_freq < M4_FREQ_THRESHOLD_HZ) {
								scale = 1000; // M4+ uses KHz
							}
						}
					}

					if (e_data != nullptr) {
						parse_freq_data(e_data, g_ecpu_freqs, scale);
					}
					if (p_data != nullptr) {
						parse_freq_data(p_data, g_pcpu_freqs, scale);
					}

					found = not g_ecpu_freqs.empty() and not g_pcpu_freqs.empty();
				}
			}
			if (found) break;
		}
		return found;
	}

	bool load_ioreport_functions() {
		g_iokit_handle = dlopen("/usr/lib/libIOReport.dylib", RTLD_NOW);
		if (g_iokit_handle == nullptr) return false;

		#define LOAD_SYM(name) name = (decltype(name))dlsym(g_iokit_handle, #name)
		LOAD_SYM(IOReportCopyChannelsInGroup);
		LOAD_SYM(IOReportCreateSubscription);
		LOAD_SYM(IOReportCreateSamples);
		LOAD_SYM(IOReportCreateSamplesDelta);
		LOAD_SYM(IOReportChannelGetChannelName);
		LOAD_SYM(IOReportStateGetCount);
		LOAD_SYM(IOReportStateGetResidency);
		LOAD_SYM(IOReportStateGetNameForIndex);
		LOAD_SYM(IOReportChannelGetFormat);
		LOAD_SYM(IOReportChannelGetGroup);
		LOAD_SYM(IOReportChannelGetUnitLabel);
		LOAD_SYM(IOReportSimpleGetIntegerValue);
		#undef LOAD_SYM

		return IOReportCopyChannelsInGroup and IOReportCreateSubscription and
		       IOReportCreateSamples and IOReportCreateSamplesDelta and
		       IOReportChannelGetChannelName and IOReportChannelGetFormat and
		       IOReportStateGetCount and IOReportStateGetResidency and
		       IOReportStateGetNameForIndex and IOReportChannelGetGroup and
		       IOReportChannelGetUnitLabel and IOReportSimpleGetIntegerValue;
	}

	int get_os_major() {
		char version[32] = {};
		size_t size = sizeof(version) - 1;
		int major = 0;
		if (sysctlbyname("kern.osproductversion", version, &size, nullptr, 0) == 0)
			std::from_chars(version, version + strlen(version), major);
		return major;
	}

	void set_number(CFMutableDictionaryRef dict, CFStringRef key, const int64_t value) {
		const ScopedCFType number(CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value));
		CFDictionarySetValue(dict, key, number.obj);
	}

	CFMutableDictionaryRef create_dict() {
		return CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	}

	//? Append a channel for an energy counter in nJ of an AppleCLPC driver
	void append_clpc_channel(CFMutableArrayRef channels, const uint64_t driver, const int64_t id, CFStringRef name) {
		//? IOReportTypes.h: simple integer, power category, one element
		constexpr int64_t channel_type = 1LL | (2LL << 16) | (1LL << 32);
		constexpr int64_t nanojoule = (3LL << 56) | (118LL << 32);

		const CFMutableArrayRef legend = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
		const ScopedCFType scoped_legend(legend);
		for (const int64_t value : {id, channel_type}) {
			const ScopedCFType number(CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value));
			CFArrayAppendValue(legend, number.obj);
		}
		CFArrayAppendValue(legend, name);

		const CFMutableDictionaryRef info = create_dict();
		const ScopedCFType scoped_info(info);
		set_number(info, CFSTR("IOReportChannelUnit"), nanojoule);

		const CFMutableDictionaryRef channel = create_dict();
		const ScopedCFType scoped_channel(channel);
		set_number(channel, CFSTR("DriverID"), static_cast<int64_t>(driver));
		CFDictionarySetValue(channel, CFSTR("DriverName"), CFSTR("AppleCLPC"));
		CFDictionarySetValue(channel, CFSTR("IOReportGroupName"), CFSTR("CLPC"));
		CFDictionarySetValue(channel, CFSTR("IOReportSubGroupName"), CFSTR("Energy Counters"));
		CFDictionarySetValue(channel, CFSTR("IOReportChannelInfo"), info);
		CFDictionarySetValue(channel, CFSTR("LegendChannel"), legend);
		CFArrayAppendValue(channels, channel);
	}

	void append_clpc_channels(CFMutableArrayRef channels) {
		if (g_os_major != Clpc::os_major) return;
		io_iterator_t iterator = 0;
		if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("AppleCLPC"), &iterator) != kIOReturnSuccess) return;
		const ScopedIOObject scoped_iter(iterator);

		while (const io_object_t entry = IOIteratorNext(iterator)) {
			const ScopedIOObject scoped_entry(entry);
			uint64_t driver = 0;
			if (IORegistryEntryGetRegistryEntryID(entry, &driver) != kIOReturnSuccess) continue;
			const ScopedCFType bundle(IORegistryEntryCreateCFProperty(entry, CFSTR("CFBundleIdentifier"), kCFAllocatorDefault, 0));
			if (bundle.obj == nullptr or CFGetTypeID(bundle.obj) != CFStringGetTypeID()) continue;

			const auto keys = std::ranges::find(Clpc::keys, cfstring_to_string(static_cast<CFStringRef>(bundle.obj)), &Clpc::Keys::bundle);
			if (keys == Clpc::keys.end()) continue;
			append_clpc_channel(channels, driver, Clpc::channel_id(Clpc::cpu_index, keys->cpu), CFSTR("CPU Energy"));
			append_clpc_channel(channels, driver, Clpc::channel_id(Clpc::gpu_index, keys->gpu), CFSTR("GPU Energy"));
			append_clpc_channel(channels, driver, Clpc::channel_id(Clpc::ane_index, keys->ane), CFSTR("ANE"));
		}
	}

	CFArrayRef get_channels(CFDictionaryRef dict) {
		const CFTypeRef channels = dict == nullptr ? nullptr : CFDictionaryGetValue(dict, CFSTR("IOReportChannels"));
		if (channels == nullptr or CFGetTypeID(channels) != CFArrayGetTypeID()) return nullptr;
		return static_cast<CFArrayRef>(channels);
	}

	// Initialize IOReport subscription
	bool init_subscription() {
		const ScopedCFType cpu_states(IOReportCopyChannelsInGroup(CFSTR("CPU Stats"), CFSTR("CPU Complex Performance States"), 0, 0, 0));
		const ScopedCFType energy(IOReportCopyChannelsInGroup(CFSTR("Energy Model"), nullptr, 0, 0, 0));
		const auto cpu_dict = static_cast<CFDictionaryRef>(cpu_states.obj);
		const auto energy_dict = static_cast<CFDictionaryRef>(energy.obj);
		if (cpu_dict == nullptr and energy_dict == nullptr) return false;

		const CFMutableArrayRef channels = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
		const ScopedCFType scoped_channels(channels);
		if (const auto states = get_channels(cpu_dict))
			CFArrayAppendArray(channels, states, CFRangeMake(0, CFArrayGetCount(states)));
		if (const auto counters = get_channels(energy_dict)) {
			for (CFIndex i = 0; i < CFArrayGetCount(counters); i++) {
				const auto counter = static_cast<IOReportSampleRef>(CFArrayGetValueAtIndex(counters, i));
				if (IOReport::parse_energy(cfstring_to_string(IOReportChannelGetChannelName(counter))) != IOReport::Energy::None)
					CFArrayAppendValue(channels, counter);
			}
		}
		append_clpc_channels(channels);

		g_channels = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, cpu_dict != nullptr ? cpu_dict : energy_dict);
		CFDictionarySetValue(g_channels, CFSTR("IOReportChannels"), channels);
		g_subscription = IOReportCreateSubscription(nullptr, g_channels, &g_sub_channels, 0, nullptr);

		return g_subscription != nullptr and g_sub_channels != nullptr;
	}
}

namespace IOReport {

	// Internal cleanup (caller must hold g_mutex)
	static void cleanup_internal() {
		// Release CF objects first, before closing the library handle
		if (g_last_sample != nullptr) {
			CFRelease(g_last_sample);
			g_last_sample = nullptr;
		}
		if (g_channels != nullptr) {
			CFRelease(g_channels);
			g_channels = nullptr;
		}
		if (g_subscription != nullptr) {
			CFRelease(g_subscription);
			g_subscription = nullptr;
		}
		if (g_sub_channels != nullptr) {
			CFRelease(g_sub_channels);
			g_sub_channels = nullptr;
		}
		// Close library handle last, after all CF objects are released
		if (g_iokit_handle != nullptr) {
			dlclose(g_iokit_handle);
			g_iokit_handle = nullptr;
		}
		g_available = false;
	}

	bool init() {
		std::lock_guard<std::mutex> lock(g_mutex);
		//? Also remember a failure, since trying is slow and the result won't change
		if (g_initialized) return g_available;
		g_initialized = true;

		// Load IOReport functions
		if (not load_ioreport_functions()) {
			cleanup_internal();
			return false;
		}

		// Frequencies stay unknown without the tables, power doesn't need them
		load_cpu_frequencies();
		g_os_major = get_os_major();

		// Initialize subscription
		if (not init_subscription()) {
			cleanup_internal();
			return false;
		}

		g_available = true;
		return true;
	}

	void cleanup() {
		std::lock_guard<std::mutex> lock(g_mutex);
		cleanup_internal();
		g_initialized = false;
	}

	bool is_available() {
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_available;
	}

	Cluster parse_cluster(std::string_view channel) {
		//? Ultra chips prefix every channel with its die, "DIE_0_PCPM"
		if (channel.starts_with("DIE_")) {
			const auto die_end = channel.find('_', 4);
			if (die_end == std::string_view::npos) return Cluster::None;
			channel.remove_prefix(die_end + 1);
		}
		Cluster cluster = Cluster::None;
		if (channel.starts_with("ECPM")) cluster = Cluster::Efficiency;
		else if (channel.starts_with("PCPM")) cluster = Cluster::Performance;
		else return Cluster::None;

		//? Chips with several clusters of one type number them: "PCPM", "PCPM1". Skips "PCPM_IDLE".
		channel.remove_prefix(4);
		const bool numbered = std::ranges::all_of(channel, [](const char c) { return c >= '0' and c <= '9'; });
		return numbered ? cluster : Cluster::None;
	}

	Energy parse_energy(std::string_view channel) {
		//? "CPU Energy", on Ultra chips "DIE_0_CPU Energy". Per cluster and core counters have other names.
		if (channel.ends_with("CPU Energy")) return Energy::Cpu;
		if (channel == "GPU Energy") return Energy::Gpu;
		//? "ANE", "ANE0" or "ANE0_1", depending on the chip
		if (channel.starts_with("ANE")) return Energy::Ane;
		return Energy::None;
	}

	std::optional<double> pick_power(const PowerSources& sources, const std::optional<double> system_watts, const bool model_freezes) {
		if (sources.clpc.has_value() or not model_freezes) return sources.clpc.has_value() ? sources.clpc : sources.energy_model;
		if (not sources.energy_model.has_value() or *sources.energy_model <= 0) return std::nullopt;
		//? The margin is wide since the system total lags behind a load step
		if (system_watts.value_or(0) > 0 and *sources.energy_model > 10 * *system_watts + 100) return std::nullopt;
		return sources.energy_model;
	}

	//? Joules per unit of an energy counter, 0 if the unit is unknown
	static double joules_per_unit(const std::string_view unit) {
		if (unit.starts_with("nJ")) return 1e-9;
		if (unit.starts_with("uJ") or unit.starts_with("\xc2\xb5J")) return 1e-6;
		if (unit.starts_with("mJ")) return 1e-3;
		return 0;
	}

	//? Add an energy counter to the power of its component
	static void process_energy_sample(IOReportSampleRef sample, const double seconds, PowerSources& cpu, PowerSources& gpu, PowerSources& ane) {
		const auto energy = parse_energy(cfstring_to_string(IOReportChannelGetChannelName(sample)));
		if (energy == Energy::None) return;
		const double unit = joules_per_unit(cfstring_to_string(IOReportChannelGetUnitLabel(sample)));
		const int64_t value = IOReportSimpleGetIntegerValue(sample, 0);
		//? Negative deltas are IOReport's invalid value or a counter reset
		if (unit == 0 or value < 0) return;

		auto& sources = energy == Energy::Cpu ? cpu : energy == Energy::Gpu ? gpu : ane;
		const bool is_clpc = cfstring_to_string(IOReportChannelGetGroup(sample)) == "CLPC";
		auto& watts = is_clpc ? sources.clpc : sources.energy_model;
		watts = watts.value_or(0) + static_cast<double>(value) * unit / seconds;
	}

	//? Residency weighted frequency summed over all clusters of one core type
	struct FreqSum {
		int64_t residency = 0;
		double weighted = 0;

		uint32_t average() const {
			return residency > 0 ? static_cast<uint32_t>(weighted / static_cast<double>(residency)) : 0;
		}
	};

	//? Add an IOReport channel sample to the sum of its core type, if it's a cpu cluster
	//? Must be called with g_mutex held
	static void process_channel_sample(IOReportSampleRef sample, FreqSum& e_sum, FreqSum& p_sum) {
		const auto cluster = parse_cluster(cfstring_to_string(IOReportChannelGetChannelName(sample)));
		if (cluster == Cluster::None) return;

		const auto& freq_table = cluster == Cluster::Efficiency ? g_ecpu_freqs : g_pcpu_freqs;
		auto& sum = cluster == Cluster::Efficiency ? e_sum : p_sum;

		//? Matches powermetrics "HW active frequency"
		const int32_t state_count = IOReportStateGetCount(sample);
		for (int32_t s = 0; s < state_count; s++) {
			const int64_t residency = IOReportStateGetResidency(sample, s);
			if (residency <= 0) continue;

			//? Active states are named "V<frequency index>P<n>", others are "IDLE" and "DOWN"
			const std::string name = cfstring_to_string(IOReportStateGetNameForIndex(sample, s));
			if (not name.starts_with('V')) continue;
			size_t freq_idx = 0;
			const auto [end, error] = std::from_chars(name.data() + 1, name.data() + name.size(), freq_idx);
			if (error != std::errc{} or end == name.data() + name.size() or *end != 'P' or freq_idx >= freq_table.size()) continue;

			sum.residency += residency;
			sum.weighted += static_cast<double>(residency) * freq_table[freq_idx];
		}
	}

	Sample sample(const std::optional<double> system_watts) {
		std::lock_guard<std::mutex> lock(g_mutex);
		if (not g_available) return {};

		const CFDictionaryRef current = IOReportCreateSamples(g_subscription, g_sub_channels, nullptr);
		if (current == nullptr) return {};
		const auto now = std::chrono::steady_clock::now();
		const double seconds = std::chrono::duration<double>(now - g_last_sample_time).count();
		const ScopedCFType previous(std::exchange(g_last_sample, current));
		g_last_sample_time = now;
		if (previous.obj == nullptr or seconds <= 0) return {};

		const ScopedCFType delta(IOReportCreateSamplesDelta(static_cast<CFDictionaryRef>(previous.obj), current, nullptr));
		// Manually iterate over IOReport channels (avoids Objective-C blocks for GCC compat)
		const CFArrayRef channels = get_channels(static_cast<CFDictionaryRef>(delta.obj));
		if (channels == nullptr) return {};

		FreqSum e_sum, p_sum;
		PowerSources cpu, gpu, ane;
		for (CFIndex i = 0; i < CFArrayGetCount(channels); i++) {
			const auto channel = static_cast<IOReportSampleRef>(CFArrayGetValueAtIndex(channels, i));
			if (channel == nullptr) continue;
			if (IOReportChannelGetFormat(channel) == kIOReportFormatState) process_channel_sample(channel, e_sum, p_sum);
			else process_energy_sample(channel, seconds, cpu, gpu, ane);
		}

		const bool model_freezes = g_os_major >= Clpc::os_major;
		return {
			.e_freq_mhz = e_sum.average(),
			.p_freq_mhz = p_sum.average(),
			.cpu_watts = pick_power(cpu, system_watts, model_freezes),
			.gpu_watts = pick_power(gpu, system_watts, model_freezes),
			.ane_watts = pick_power(ane, system_watts, model_freezes),
		};
	}

}
