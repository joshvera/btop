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
*/

#include <gtest/gtest.h>
#include "../src/osx/ioreport.hpp"

TEST(IOReportTest, ParsesEveryClusterOfACoreType) {
	using enum IOReport::Cluster;
	EXPECT_EQ(IOReport::parse_cluster("ECPM"), Efficiency);
	EXPECT_EQ(IOReport::parse_cluster("PCPM"), Performance);
	//? M4 Max has two P clusters
	EXPECT_EQ(IOReport::parse_cluster("PCPM1"), Performance);
	EXPECT_EQ(IOReport::parse_cluster("DIE_1_PCPM1"), Performance);
	for (const auto* other : {"", "PCPM_IDLE", "PCPM1_IDLE", "PCPU", "ECPU", "DIE_0", "GPUPH"})
		EXPECT_EQ(IOReport::parse_cluster(other), None) << other;
}

TEST(IOReportTest, ParsesOnlyComponentTotals) {
	using enum IOReport::Energy;
	EXPECT_EQ(IOReport::parse_energy("CPU Energy"), Cpu);
	EXPECT_EQ(IOReport::parse_energy("DIE_1_CPU Energy"), Cpu);
	EXPECT_EQ(IOReport::parse_energy("GPU Energy"), Gpu);
	EXPECT_EQ(IOReport::parse_energy("ANE0_1"), Ane);
	for (const auto* other : {"", "ECPU", "PCPU10", "GPU SRAM", "DRAM", "DCS"})
		EXPECT_EQ(IOReport::parse_energy(other), None) << other;
}

TEST(IOReportTest, PicksAReliablePowerSource) {
	using IOReport::pick_power;
	constexpr auto none = std::nullopt;
	//? Up to macOS 26 a 0 of the energy model is an idle component
	EXPECT_EQ(pick_power({none, 0.0}, 40.0, false), 0.0);
	EXPECT_EQ(pick_power({none, 5.0}, none, false), 5.0);
	EXPECT_EQ(pick_power({none, none}, 40.0, false), none);
	//? From macOS 27 it can be frozen, or catch up in one sample
	EXPECT_EQ(pick_power({none, 0.0}, 40.0, true), none);
	EXPECT_EQ(pick_power({none, 5.0}, 40.0, true), 5.0);
	EXPECT_EQ(pick_power({none, 617.0}, 7.0, true), none);
	//? CLPC always wins, also with a valid 0
	EXPECT_EQ(pick_power({0.0, 5.0}, 40.0, true), 0.0);
	EXPECT_EQ(pick_power({15.0, 0.0}, 40.0, true), 15.0);
}

// Test IOReport initialization and cleanup
TEST(IOReportTest, InitAndCleanup) {
	// Ensure clean state
	IOReport::cleanup();

	bool available = IOReport::init();

	if (available) {
		EXPECT_TRUE(IOReport::is_available());
		IOReport::cleanup();
		EXPECT_FALSE(IOReport::is_available());
	} else {
		// init() failed (not on Apple Silicon or missing privileges)
		EXPECT_FALSE(IOReport::is_available());
	}
}

// Test that double init is safe
TEST(IOReportTest, DoubleInitIsSafe) {
	IOReport::cleanup();

	bool first = IOReport::init();
	bool second = IOReport::init();

	// Both calls should return the same result
	EXPECT_EQ(first, second);
	EXPECT_EQ(first, IOReport::is_available());

	IOReport::cleanup();
}

// Test that double cleanup is safe
TEST(IOReportTest, DoubleCleanupIsSafe) {
	IOReport::cleanup();
	IOReport::init();

	// Should not crash or cause issues
	IOReport::cleanup();
	IOReport::cleanup();

	EXPECT_FALSE(IOReport::is_available());
}

// Test frequency values are sensible when available
TEST(IOReportTest, FrequencyValuesAreSensible) {
	IOReport::cleanup();

	if (!IOReport::init()) {
		GTEST_SKIP() << "IOReport not available on this system";
	}

	const auto sample = IOReport::sample();
	uint32_t e_freq = sample.e_freq_mhz;
	uint32_t p_freq = sample.p_freq_mhz;

	// Frequencies should either be 0 (no sample yet) or within reasonable bounds
	// Apple Silicon CPUs run between ~600 MHz and ~4500 MHz
	constexpr uint32_t MIN_FREQ = 500;
	constexpr uint32_t MAX_FREQ = 9000;

	if (e_freq > 0) {
		EXPECT_GE(e_freq, MIN_FREQ) << "E-cluster frequency too low: " << e_freq << " MHz";
		EXPECT_LE(e_freq, MAX_FREQ) << "E-cluster frequency too high: " << e_freq << " MHz";
	}

	if (p_freq > 0) {
		EXPECT_GE(p_freq, MIN_FREQ) << "P-cluster frequency too low: " << p_freq << " MHz";
		EXPECT_LE(p_freq, MAX_FREQ) << "P-cluster frequency too high: " << p_freq << " MHz";
	}

	IOReport::cleanup();
}

// Test CPU Frequency fetch when not available
TEST(IOReportTest, GetCpuFrequenciesWhenNotAvailable) {
	// Ensure cleanup
	IOReport::cleanup();
	
	const auto sample = IOReport::sample();
	EXPECT_EQ(sample.e_freq_mhz, 0u);
	EXPECT_EQ(sample.p_freq_mhz, 0u);
}
