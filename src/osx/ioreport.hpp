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

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace IOReport {

	enum class Cluster { None, Efficiency, Performance };

	//* Get the core type of a "CPU Complex Performance States" channel, None if it isn't a cpu cluster
	Cluster parse_cluster(std::string_view channel);

	enum class Energy { None, Cpu, Gpu, Ane };

	//* Get the component an energy counter belongs to, None if it only covers a part of one
	Energy parse_energy(std::string_view channel);

	//* Power of one component in watts from each source that has it
	struct PowerSources {
		std::optional<double> clpc;
		std::optional<double> energy_model;
	};

	//* Pick the source to trust. With <model_freezes> (macOS 27 and later) the energy model can read 0
	//* for a while and then catch up in one spike far above <system_watts>, both are no reading.
	std::optional<double> pick_power(const PowerSources& sources, std::optional<double> system_watts, bool model_freezes);

	//* Initialize IOReport subscription for CPU stats and energy counters
	bool init();

	//* Cleanup IOReport resources
	void cleanup();

	//* Frequency and power averaged over the time since the previous sample
	struct Sample {
		uint32_t e_freq_mhz = 0; // 0 when unknown
		uint32_t p_freq_mhz = 0;
		std::optional<double> cpu_watts, gpu_watts, ane_watts; // empty when there is no reliable reading
	};

	//* Take a sample. The first one has nothing to compare to and is empty.
	//* <system_watts> is used to recognize wrong readings
	Sample sample(std::optional<double> system_watts = std::nullopt);

	//* Check if IOReport is available and initialized
	bool is_available();

}
