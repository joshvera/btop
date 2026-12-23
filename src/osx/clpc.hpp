/* AppleCLPC energy counter IDs for macOS 27.

Ported from macmon, https://github.com/vladkens/macmon (src/clpc.rs), which
generates them from the AppleCLPC drivers of macOS 27.2. Its license:

MIT License

Copyright (c) 2024 vladkens

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

indent = tab
tab-size = 4
*/

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace Clpc {

	//* The macOS release the IDs belong to
	inline constexpr int os_major = 27;

	//* Position of each counter in the report table, the upper half of its channel ID
	inline constexpr uint32_t cpu_index = 16, gpu_index = 25, ane_index = 24;

	//* Lower half of the channel IDs, different for every driver
	struct Keys {
		std::string_view bundle;
		uint32_t cpu, gpu, ane;
	};

	inline constexpr auto keys = std::to_array<Keys>({
		{"com.apple.driver.AppleT6000CLPCv3", 0x47479059, 0x4519bf1e, 0x9aaa17f8},
		{"com.apple.driver.AppleT6002CLPC", 0xb501816b, 0x9e2c3e8b, 0x14d5a574},
		{"com.apple.driver.AppleT6020CLPC", 0xe301cd75, 0x8f34cc7a, 0x7415fb0f},
		{"com.apple.driver.AppleT6022CLPC", 0x76f5fd21, 0x90624499, 0x3c097307},
		{"com.apple.driver.AppleT6030CLPC", 0xbe03a01a, 0x472d6c9c, 0xb8990c38},
		{"com.apple.driver.AppleT6031CLPC", 0xd81e0084, 0x1085f98b, 0x313a3be1},
		{"com.apple.driver.AppleT6032CLPC", 0xf4a21308, 0x85e80513, 0x63dc8e25},
		{"com.apple.driver.AppleT6041CLPC", 0x263cf1f0, 0x22e4cf59, 0x7849fb5c},
		{"com.apple.driver.AppleT6050CLPC", 0xd3ab60bb, 0x27cd4ce5, 0x8c0f1c59},
		{"com.apple.driver.AppleT6050dCLPC", 0x18b3010e, 0xedeca11a, 0x188bd883},
		{"com.apple.driver.AppleT8103CLPCv3", 0x2cdd31f2, 0x21becf42, 0x0667fb81},
		{"com.apple.driver.AppleT8112CLPC", 0xb5435137, 0x638d9d52, 0xea089c36},
		{"com.apple.driver.AppleT8122CLPC", 0x54b51c99, 0xce2dd9dc, 0x960afe2f},
		{"com.apple.driver.AppleT8132CLPC", 0x4a854d94, 0x3b3e3b79, 0x1ff4a9ec},
		{"com.apple.driver.AppleT8140CLPC", 0x9bf54436, 0xef70589c, 0x569d941b},
		{"com.apple.driver.AppleT8142CLPC", 0x43708744, 0x6a010933, 0xbc5efdf0},
		{"com.apple.driver.AppleT8152CLPC", 0x485d4bfc, 0x11784654, 0x9380c6bb},
	});

	constexpr int64_t channel_id(const uint32_t index, const uint32_t key) {
		return static_cast<int64_t>(index) << 32 | key;
	}

}
