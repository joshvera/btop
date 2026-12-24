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

//? ━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
//? CPU Box Property Tests
//?
//? These tests call the ACTUAL Cpu::draw() function with controlled inputs and
//? validate that the output is a properly formed box. This catches real bugs
//? in the rendering code - not just a simulator.
//? ━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "btop_config.hpp"
#include "btop_draw.hpp"
#include "btop_shared.hpp"
#include "btop_theme.hpp"
#include "btop_tools.hpp"

namespace {

using std::string;
using std::vector;

//? Helper: Strip ANSI escape codes from a string
string StripAnsi(const string& input) {
	string stripped;
	stripped.reserve(input.size());
	for (size_t i = 0; i < input.size(); i++) {
		if (input[i] == '\x1b' and i + 1 < input.size() and input[i + 1] == '[') {
			i += 2;
			while (i < input.size() and std::isalpha(static_cast<unsigned char>(input[i])) == 0) i++;
		}
		else stripped.push_back(input[i]);
	}
	return stripped;
}

//? Virtual terminal buffer that renders cursor-positioned output to a 2D grid
class TerminalBuffer {
	vector<vector<string>> grid;  // 2D grid of UTF-8 characters
	int cursor_row = 0;
	int cursor_col = 0;
	int height_, width_;

public:
	TerminalBuffer(int height, int width)
		: grid(height, vector<string>(width, " ")), height_(height), width_(width) {}

	void render(const string& input) {
		size_t i = 0;
		while (i < input.size()) {
			if (input[i] == '\x1b' && i + 1 < input.size() && input[i + 1] == '[') {
				// Parse ANSI escape sequence
				size_t j = i + 2;
				while (j < input.size() && (std::isdigit(input[j]) || input[j] == ';')) j++;
				if (j < input.size()) {
					char cmd = input[j];
					string params = input.substr(i + 2, j - i - 2);
					handleEscapeSequence(cmd, params);
				}
				i = j + 1;
			} else if (input[i] == '\n') {
				cursor_row++;
				cursor_col = 0;
				i++;
			} else {
				// Regular character - determine UTF-8 length
				unsigned char c = input[i];
				size_t len = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
				if (i + len <= input.size()) {
					string ch = input.substr(i, len);
					writeChar(ch);
				}
				i += len;
			}
		}
	}

	//? Extract lines from the grid (for use with existing validator)
	vector<string> extractLines() const {
		vector<string> lines;
		for (const auto& row : grid) {
			string line;
			for (const auto& ch : row) {
				line += ch;
			}
			// Trim trailing spaces
			while (!line.empty() && line.back() == ' ') {
				line.pop_back();
			}
			lines.push_back(line);
		}
		return lines;
	}

	//? Debug: dump the grid
	string dump() const {
		string out;
		for (int r = 0; r < height_; r++) {
			for (int c = 0; c < width_; c++) {
				out += grid[r][c];
			}
			out += "\n";
		}
		return out;
	}

private:
	void handleEscapeSequence(char cmd, const string& params) {
		if (cmd == 'f' || cmd == 'H') {
			// Cursor position: \e[row;colf or \e[row;colH
			auto sep = params.find(';');
			if (sep != string::npos) {
				cursor_row = std::stoi(params.substr(0, sep)) - 1;  // 1-indexed to 0-indexed
				cursor_col = std::stoi(params.substr(sep + 1)) - 1;
			} else if (!params.empty()) {
				cursor_row = std::stoi(params) - 1;
				cursor_col = 0;
			}
		} else if (cmd == 'C') {
			// Move cursor right
			int n = params.empty() ? 1 : std::stoi(params);
			cursor_col += n;
		} else if (cmd == 'A') {
			// Move cursor up
			int n = params.empty() ? 1 : std::stoi(params);
			cursor_row -= n;
		} else if (cmd == 'B') {
			// Move cursor down
			int n = params.empty() ? 1 : std::stoi(params);
			cursor_row += n;
		} else if (cmd == 'D') {
			// Move cursor left
			int n = params.empty() ? 1 : std::stoi(params);
			cursor_col -= n;
		}
		// Ignore color codes (m), clear codes (J, K), etc.
	}

	void writeChar(const string& ch) {
		if (cursor_row >= 0 && cursor_row < height_ &&
		    cursor_col >= 0 && cursor_col < width_) {
			grid[cursor_row][cursor_col] = ch;
		}
		cursor_col++;
	}
};

//? Helper: Split UTF-8 string into individual characters
vector<string> Utf8Split(const string& s) {
	vector<string> chars;
	for (size_t i = 0; i < s.size();) {
		unsigned char c = s[i];
		size_t len = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
		if (i + len > s.size()) break;
		chars.push_back(s.substr(i, len));
		i += len;
	}
	return chars;
}

//? Box validation result
struct BoxValidationResult {
	bool valid = true;
	string error;
	int row = -1;
	int col = -1;

	explicit operator bool() const { return valid; }
	static BoxValidationResult Ok() { return {}; }
	static BoxValidationResult Fail(const string& msg, int r = -1, int c = -1) {
		return {false, msg, r, c};
	}
};

//? Validates box structure: corners, edges, consistent width
class BoxStructureValidator {
public:
	BoxValidationResult Validate(const vector<string>& lines) const {
		if (lines.empty()) return BoxValidationResult::Fail("Empty box");

		// Find the actual box lines (those that start/end with box characters)
		vector<string> box_lines;
		for (const auto& line : lines) {
			string stripped = StripAnsi(line);
			if (stripped.empty()) continue;

			auto chars = Utf8Split(stripped);
			if (chars.empty()) continue;

			// Check if this looks like a box line (starts with box char)
			if (IsBoxChar(chars.front())) {
				box_lines.push_back(stripped);
			}
		}

		if (box_lines.empty()) return BoxValidationResult::Fail("No box lines found");
		if (box_lines.size() < 3) return BoxValidationResult::Fail("Box too short (< 3 lines)");

		// Validate width consistency
		const size_t width = Tools::ulen(box_lines.front());
		if (width < 3) return BoxValidationResult::Fail("Box too narrow");

		for (size_t i = 0; i < box_lines.size(); ++i) {
			size_t line_width = Tools::ulen(box_lines[i]);
			if (line_width != width) {
				return BoxValidationResult::Fail(
					"Row " + std::to_string(i) + " width mismatch: expected " +
					std::to_string(width) + ", got " + std::to_string(line_width),
					(int)i);
			}
		}

		// Validate corners
		auto top = Utf8Split(box_lines.front());
		auto bot = Utf8Split(box_lines.back());

		if (!IsCorner(top.front())) return BoxValidationResult::Fail("Invalid TL corner: " + top.front(), 0, 0);
		if (!IsCorner(top.back())) return BoxValidationResult::Fail("Invalid TR corner: " + top.back(), 0, (int)width - 1);
		if (!IsCorner(bot.front())) return BoxValidationResult::Fail("Invalid BL corner: " + bot.front(), (int)box_lines.size() - 1, 0);
		if (!IsCorner(bot.back())) return BoxValidationResult::Fail("Invalid BR corner: " + bot.back(), (int)box_lines.size() - 1, (int)width - 1);

		// Validate vertical edges for middle rows
		for (size_t r = 1; r + 1 < box_lines.size(); ++r) {
			auto row = Utf8Split(box_lines[r]);
			if (row.empty()) return BoxValidationResult::Fail("Empty row", (int)r);

			if (!IsVertical(row.front())) {
				return BoxValidationResult::Fail("Invalid left edge: " + row.front(), (int)r, 0);
			}
			if (!IsVertical(row.back())) {
				return BoxValidationResult::Fail("Invalid right edge: " + row.back(), (int)r, (int)width - 1);
			}
		}

		return BoxValidationResult::Ok();
	}

private:
	static bool IsBoxChar(const string& s) {
		static const std::set<string> kBoxChars = {
			"┌", "┐", "└", "┘", "╭", "╮", "╰", "╯",
			"│", "─", "├", "┤", "┬", "┴", "┼"
		};
		return kBoxChars.count(s);
	}

	static bool IsCorner(const string& s) {
		static const std::set<string> kCorners = {"┌", "┐", "└", "┘", "╭", "╮", "╰", "╯"};
		return kCorners.count(s);
	}

	static bool IsVertical(const string& s) {
		return s == "│" || s == "├" || s == "┤" || IsCorner(s);
	}
};

//? Test fixture that sets up the environment for Cpu::draw()
class CpuDrawIntegrationTest : public ::testing::Test {
protected:
	void SetUp() override {
		// Initialize Config with default values needed for drawing
		InitConfig();

		// Initialize Theme with default colors
		InitTheme();

		// Initialize global state
		InitGlobals();

		// Calculate box sizes (this sets internal b_width, b_columns, etc.)
		Draw::calcSizes();
	}

	void TearDown() override {
		// Reset state if needed
	}

	void InitConfig() {
		// Set required config values
		Config::bools["tty_mode"] = false;
		Config::bools["truecolor"] = true;
		Config::bools["lowcolor"] = false;
		Config::bools["rounded_corners"] = true;
		Config::bools["cpu_single_graph"] = false;
		Config::bools["check_temp"] = false;
		Config::bools["show_cpu_watts"] = false;
		Config::bools["show_coretemp"] = true;
		Config::bools["cpu_bottom"] = false;
		Config::bools["cpu_invert_lower"] = false;
		Config::bools["mem_below_net"] = false;
		Config::bools["proc_left"] = false;
		Config::bools["background_update"] = true;
		Config::bools["show_detailed"] = false;
		Config::bools["proc_gradient"] = false;
		Config::bools["show_battery"] = false;
		Config::bools["show_battery_watts"] = false;
		Config::bools["show_uptime"] = false;
		Config::bools["show_cpu_freq"] = false;

		Config::strings["graph_symbol"] = "braille";
		Config::strings["graph_symbol_cpu"] = "default";
		Config::strings["cpu_graph_upper"] = "total";
		Config::strings["cpu_graph_lower"] = "total";
		Config::strings["temp_scale"] = "celsius";
		Config::strings["shown_boxes"] = "cpu";
		Config::strings["proc_sorting"] = "cpu direct";
		Config::strings["clock_format"] = "";
		Config::strings["custom_cpu_name"] = "";
#ifdef __linux__
		Config::strings["freq_mode"] = "current";
#endif
#ifdef GPU_SUPPORT
		Config::strings["show_gpu_info"] = "Off";
#endif

		Config::ints["update_ms"] = 1000;
		Config::ints["proc_per_core"] = 0;
		Config::ints["selected_pid"] = 0;

		Config::current_preset = 0;
		Config::current_boxes = {"cpu"};
	}

	void InitTheme() {
		// Set up minimal theme colors (empty strings = no color codes)
		Theme::colors["main_fg"] = "";
		Theme::colors["main_bg"] = "";
		Theme::colors["title"] = "";
		Theme::colors["hi_fg"] = "";
		Theme::colors["cpu_box"] = "";
		Theme::colors["mem_box"] = "";
		Theme::colors["net_box"] = "";
		Theme::colors["proc_box"] = "";
		Theme::colors["div_line"] = "";
		Theme::colors["meter_bg"] = "";
		Theme::colors["core_p_fg"] = "";
		Theme::colors["core_e_fg"] = "";
		Theme::colors["inactive_fg"] = "";
		Theme::colors["graph_text"] = "";
		Theme::colors["process_start"] = "";
		Theme::colors["process_mid"] = "";
		Theme::colors["process_end"] = "";

		// Set up gradients (101 entries each)
		std::array<string, 101> empty_gradient;
		for (auto& s : empty_gradient) s = "";
		Theme::gradients["cpu"] = empty_gradient;
		Theme::gradients["temp"] = empty_gradient;
		Theme::gradients["free"] = empty_gradient;
		Theme::gradients["cached"] = empty_gradient;
		Theme::gradients["used"] = empty_gradient;
		Theme::gradients["download"] = empty_gradient;
		Theme::gradients["upload"] = empty_gradient;
		Theme::gradients["process"] = empty_gradient;
	}

	void InitGlobals() {
		// Terminal size
		Term::width = 120;
		Term::height = 40;

		// Core count
		Shared::coreCount = 8;

		// CPU info
		Cpu::cpuName = "Test CPU";
		Cpu::cpuHz = "";
		Cpu::available_fields = {"total"};
		Cpu::got_sensors = false;
		Cpu::cpu_temp_only = false;
		Cpu::has_battery = false;
		Cpu::supports_watts = false;
		Cpu::shown = true;
		Cpu::redraw = true;

		SetHybridCores(4, 4);
	}

	//? E-cores come first, as on Apple Silicon
	static void SetHybridCores(int p_cores, int e_cores) {
		Shared::coreCount = p_cores + e_cores;
		Cpu::core_types.assign(e_cores, Cpu::CoreType::Efficiency);
		Cpu::core_types.insert(Cpu::core_types.end(), p_cores, Cpu::CoreType::Performance);
		Cpu::core_freqs = {.performance = 3200, .efficiency = 2100};
		Config::bools["show_core_type"] = true;
		Config::bools["cpu_cluster_cores"] = true;
		Config::bools["show_cpu_freq"] = true;
		Config::bools["show_power"] = false;
		Config::bools["show_fans"] = false;
	}

#ifdef __APPLE__
	void ApplyAppleSiliconConfig(int p_cores, int e_cores) {
		SetHybridCores(p_cores, e_cores);
		Cpu::redraw = true;
		Draw::calcSizes();
	}
#endif

	//? The signature of Cpu::draw() depends on GPU support
	static string DrawCpu(const Cpu::cpu_info& cpu, bool force_redraw = true) {
	#ifdef GPU_SUPPORT
		return Cpu::draw(cpu, {}, force_redraw, false);
	#else
		return Cpu::draw(cpu, force_redraw, false);
	#endif
	}

	//? Set the terminal size and boxes, then return the lines of the cpu box
	static vector<string> DrawScreen(int width, int height, const Cpu::cpu_info& cpu, const string& boxes = "cpu mem net proc") {
		const auto old_boxes = std::exchange(Config::strings["shown_boxes"], boxes);
		Term::width = width;
		Term::height = height;
		Draw::calcSizes();
		TerminalBuffer screen(height, width);
		screen.render(Cpu::box + DrawCpu(cpu));
		Config::strings["shown_boxes"] = old_boxes;
		auto lines = screen.extractLines();
		lines.resize(Cpu::height);
		return lines;
	}

	// Create minimal cpu_info data for testing
	Cpu::cpu_info CreateTestCpuInfo() {
		Cpu::cpu_info cpu;

		// Total CPU usage
		cpu.cpu_percent["total"] = {50};

		// Per-core usage (8 cores)
		for (int i = 0; i < Shared::coreCount; ++i) {
			cpu.core_percent.push_back({std::min(20 + i * 5, 99)});
		}

		// Load average
		cpu.load_avg = {1.5, 1.2, 1.0};

		return cpu;
	}

	BoxStructureValidator validator;
};

// Test that the real Cpu::draw() produces output
TEST_F(CpuDrawIntegrationTest, DrawProducesOutput) {
	auto cpu = CreateTestCpuInfo();

	// Call the actual draw function
	string output = DrawCpu(cpu);

	// The draw function should produce output
	EXPECT_FALSE(output.empty()) << "Cpu::draw should produce output";

	// The box frame should also be set
	EXPECT_FALSE(Cpu::box.empty()) << "Cpu::box should be set after draw";
}

// Test that the box contains expected structural elements
TEST_F(CpuDrawIntegrationTest, BoxHasStructuralElements) {
	auto cpu = CreateTestCpuInfo();

	DrawCpu(cpu);
	string stripped = StripAnsi(Cpu::box);

	// Box should have corner characters
	bool has_corners = stripped.find("╭") != string::npos ||
					   stripped.find("┌") != string::npos;
	EXPECT_TRUE(has_corners) << "Box should have corner characters";

	// Box should have vertical lines
	EXPECT_TRUE(stripped.find("│") != string::npos)
		<< "Box should have vertical line characters";

	// Box should have horizontal lines
	EXPECT_TRUE(stripped.find("─") != string::npos)
		<< "Box should have horizontal line characters";
}

#ifdef __APPLE__
struct SiliconConfig {
	int p_cores;
	int e_cores;
	string name;
};

vector<SiliconConfig> BuildAppleSiliconConfigs() {
	return {
		{4, 4, "M1"},
		{8, 2, "M1_Pro"},
		{8, 2, "M1_Max"},
		{16, 4, "M1_Ultra"},
		{4, 4, "M2"},
		{6, 4, "M2_Pro_10C"},
		{8, 4, "M2_Pro_12C"},
		{8, 4, "M2_Max"},
		{16, 8, "M2_Ultra"},
		{4, 4, "M3"},
		{6, 6, "M3_Pro"},
		{5, 6, "M3_Pro_11C"},
		{12, 4, "M3_Max"},
		{10, 4, "M3_Max_14C"},
		{12, 4, "M3_Max_16C"},
		{4, 6, "M4"},
		{10, 4, "M4_Pro_12C"},
		{10, 4, "M4_Pro_14C"},
		{10, 4, "M4_Max_14C"},
		{12, 4, "M4_Max_16C"},
	};
}

vector<SiliconConfig> BuildAppleSiliconSweep() {
	vector<SiliconConfig> configs;
	for (int p = 1; p <= 8; ++p) {
		for (int e = 1; e <= 8; ++e) {
			configs.push_back({p, e, "P" + std::to_string(p) + "_E" + std::to_string(e)});
		}
	}
	return configs;
}

vector<SiliconConfig> BuildAppleSiliconTestMatrix() {
	auto configs = BuildAppleSiliconConfigs();
	auto sweep = BuildAppleSiliconSweep();
	configs.insert(configs.end(), sweep.begin(), sweep.end());
	return configs;
}

string SanitizeTestName(const string& name) {
	string sanitized;
	sanitized.reserve(name.size() + 2);
	for (char ch : name) {
		if (std::isalnum(static_cast<unsigned char>(ch)) != 0) {
			sanitized.push_back(ch);
		} else {
			sanitized.push_back('_');
		}
	}
	if (sanitized.empty() || std::isdigit(static_cast<unsigned char>(sanitized.front())) != 0) {
		sanitized.insert(sanitized.begin(), 'C');
		sanitized.insert(sanitized.begin() + 1, '_');
	}
	return sanitized;
}

class CpuDrawAppleSiliconConfigTest
	: public CpuDrawIntegrationTest
	, public ::testing::WithParamInterface<SiliconConfig> {};

TEST_P(CpuDrawAppleSiliconConfigTest, AppleSiliconLayoutHasExpectedContent) {
	const auto& cfg = GetParam();
	ApplyAppleSiliconConfig(cfg.p_cores, cfg.e_cores);

	auto cpu = CreateTestCpuInfo();

	string output = DrawCpu(cpu);
	string stripped = StripAnsi(output);

	EXPECT_FALSE(output.empty()) << cfg.name << ": Cpu::draw should produce output";

	EXPECT_TRUE(stripped.find("P-CPU") != string::npos)
		<< cfg.name << ": Apple Silicon output should contain P-CPU header";
	EXPECT_TRUE(stripped.find("E-CPU") != string::npos)
		<< cfg.name << ": Apple Silicon output should contain E-CPU header";

	EXPECT_TRUE(stripped.find("P" + std::to_string(cfg.e_cores)) != string::npos)
		<< cfg.name << ": P-core labels should start after the E-cores";
	EXPECT_TRUE(stripped.find("E0") != string::npos)
		<< cfg.name << ": Apple Silicon output should contain E-core labels (E0, E1, ...)";

	EXPECT_TRUE(stripped.find("3.2 GHz") != string::npos) << cfg.name << ": P-CPU header should show its frequency";
	EXPECT_TRUE(stripped.find("2.1 GHz") != string::npos) << cfg.name << ": E-CPU header should show its frequency";

	// Render box to virtual terminal buffer, then validate structure
	TerminalBuffer term_buf(Term::height, Term::width);
	term_buf.render(Cpu::box);
	auto lines = term_buf.extractLines();
	auto res = validator.Validate(lines);
	EXPECT_TRUE(res) << cfg.name << ": " << res.error;
}

//? Grouping must never hide cores: either every core is drawn below its header, or the plain layout is used
TEST_F(CpuDrawIntegrationTest, GroupedLayoutShowsEveryCoreOrFallsBack) {
	//? The other boxes limit the height of the cpu box
	const auto old_boxes = std::exchange(Config::strings["shown_boxes"], "cpu mem net proc");
	int grouped = 0, plain = 0;
	for (const auto& [p_cores, e_cores] : {std::pair{4, 4}, {12, 4}, {16, 8}}) {
		for (int width = 80; width <= 240; width += 20) {
			for (int height = 24; height <= 84; height += 5) {
				Term::width = width;
				Term::height = height;
				SetHybridCores(p_cores, e_cores);
				const bool power = height % 2 == 0;
				Config::bools["show_power"] = power;
				Cpu::supports_power = power;
				Draw::calcSizes();
				auto cpu = CreateTestCpuInfo();
				if (power) cpu.power = {.cpu = 13.4, .gpu = 0.32, .ane = 0.0, .system = 35.3};
				const auto output = StripAnsi(DrawCpu(cpu));
				const auto where = fmt::format("{}P+{}E at {}x{}", p_cores, e_cores, width, height);
				if (output.find("P-CPU") == string::npos) {
					EXPECT_EQ(output.find("E-CPU"), string::npos) << where;
					plain++;
					continue;
				}
				grouped++;
				EXPECT_NE(output.find("E-CPU"), string::npos) << where;
				for (int core = 0; core < p_cores + e_cores; core++) {
					const auto label = (core < e_cores ? 'E' : 'P') + std::to_string(core) + ' ';
					EXPECT_NE(output.find(label), string::npos) << where << " is missing " << label;
				}
			}
		}
	}
	Config::strings["shown_boxes"] = old_boxes;
	EXPECT_GT(grouped, 0);
	EXPECT_GT(plain, 0);
}

class CpuPowerTest : public CpuDrawIntegrationTest {
protected:
	void SetUp() override {
		CpuDrawIntegrationTest::SetUp();
		SetHybridCores(12, 4);
		Config::bools["show_power"] = true;
		Config::bools["show_fans"] = true;
		Config::bools["show_cpu_watts"] = true;
		Cpu::supports_power = true;
		Cpu::supports_watts = true;
	}

	void TearDown() override {
		Cpu::supports_power = false;
		Cpu::supports_watts = false;
		Cpu::got_sensors = false;
		CpuDrawIntegrationTest::TearDown();
	}

	Cpu::cpu_info PowerInfo() {
		auto cpu = CreateTestCpuInfo();
		cpu.usage_watts = 13.4;
		cpu.power = {.cpu = 13.4, .gpu = 0.32, .ane = 0.0, .system = 135.3};
		cpu.fan_rpm = {4943, 5335};
		cpu.temp.assign(Shared::coreCount + 1, {50});
		cpu.temp_max = 100;
		return cpu;
	}

	static string Join(const vector<string>& lines) {
		string text;
		for (const auto& line : lines) text += line + '\n';
		return text;
	}

	static size_t Count(const string& text, const string& part) {
		size_t count = 0;
		for (auto pos = text.find(part); pos != string::npos; pos = text.find(part, pos + 1)) count++;
		return count;
	}
};

TEST_F(CpuPowerTest, ShowsPowerAndFans) {
	auto cpu = PowerInfo();
	auto text = Join(DrawScreen(120, 40, cpu));
	EXPECT_NE(text.find("PWR  CPU 13.4W  GPU 0.32W  ANE 0.00W  SYS  135W"), string::npos) << text;
	EXPECT_NE(text.find("Fan 4943 5335 "), string::npos) << text;
	EXPECT_NE(text.find("Load avg: 1.50 1.20 1.00"), string::npos) << text;

	//? Unknown values are left out instead of shown as 0
	cpu.power.ane.reset();
	cpu.fan_rpm.clear();
	text = Join(DrawScreen(120, 40, cpu));
	EXPECT_NE(text.find("PWR  CPU 13.4W  GPU 0.32W  SYS  135W"), string::npos) << text;
	EXPECT_EQ(text.find("Fan"), string::npos) << text;
}

//? Power and fans must neither break the borders nor cover a core, whatever fits
TEST_F(CpuPowerTest, FitsInEverySize) {
	bool all_parts = false, some_parts = false, fans = false, no_fans = false;
	for (const bool temps : {false, true}) {
		Cpu::got_sensors = temps;
		Config::bools["check_temp"] = temps;
		Config::bools["show_coretemp"] = temps;
		for (const bool clusters : {false, true}) {
			SetHybridCores(16, 8);
			Config::bools["show_power"] = Config::bools["show_fans"] = true;
			Config::bools["cpu_cluster_cores"] = clusters;
			const auto cpu = PowerInfo();
			for (int width = 80; width <= 200; width += 4) {
				for (const int height : {24, 30, 33, 34, 40, 60}) {
					const auto lines = DrawScreen(width, height, cpu);
					const auto text = fmt::format("{}x{} temps {} clusters {}\n", width, height, temps, clusters) + Join(lines);
					const auto drawn = StripAnsi(DrawCpu(cpu));
					for (int core = 0; core < Shared::coreCount; core++) {
						const auto label = (core < 8 ? 'E' : 'P') + std::to_string(core) + ' ';
						if (drawn.find(label) != string::npos)
							EXPECT_NE(text.find(label), string::npos) << label << "is covered in " << text;
					}
					for (int row = 1; row < Cpu::height - 1; row++)
						EXPECT_TRUE(lines.at(row).ends_with("│")) << "row " << row << " of " << text;
					for (const auto& line : lines) {
						if (line.find("PWR ") != string::npos or line.find("Load avg") != string::npos or line.find("CPU ■") != string::npos)
							EXPECT_TRUE(line.ends_with("││")) << line << " in " << text;
					}
					EXPECT_LE(Count(text, "13.4W"), 1u) << text;
					if (text.find("PWR ") != string::npos) (text.find("ANE") != string::npos ? all_parts : some_parts) = true;
					(text.find("Fan ") != string::npos ? fans : no_fans) = true;
				}
			}
		}
	}
	EXPECT_TRUE(all_parts and some_parts and fans and no_fans);
}

TEST_F(CpuPowerTest, RowGrowsTheBoxOnlyIfThereIsRoom) {
	const auto cpu = PowerInfo();
	for (const int height : {24, 30, 32, 33, 34, 40}) {
		Config::bools["show_power"] = false;
		DrawScreen(80, height, cpu);
		const int cpu_height = Cpu::height, mem_height = Mem::height;
		Config::bools["show_power"] = true;
		const bool shown = Join(DrawScreen(80, height, cpu)).find("PWR ") != string::npos;
		EXPECT_EQ(shown, height >= 33) << height;
		EXPECT_EQ(Cpu::height, cpu_height + shown) << height;
		if (mem_height >= Mem::min_height) EXPECT_GE(Mem::height, Mem::min_height) << height;
	}
}

//? Without a GPU line the power row is the only place for GPU power
TEST_F(CpuPowerTest, KeepsGpuPowerWithoutAGpuLine) {
	Cpu::got_sensors = Config::bools["check_temp"] = Config::bools["show_coretemp"] = true;
	auto cpu = PowerInfo();
	bool dropped = false;
	for (int width = 60; width <= 120; width += 2) {
		const auto text = Join(DrawScreen(width, 40, cpu, "cpu"));
		const bool ane = text.find("ANE") != string::npos;
		dropped |= not ane;
		if (ane) EXPECT_NE(text.find("GPU 0.32W"), string::npos) << text;
	}
	EXPECT_TRUE(dropped);
}

//? The first power reading can arrive after the box was drawn
TEST_F(CpuPowerTest, LateCpuWattsKeepTheBorders) {
	Config::bools["show_power"] = false;
	Config::bools["cpu_cluster_cores"] = false;
	Cpu::supports_watts = false;
	const auto cpu = PowerInfo();
	DrawScreen(80, 24, cpu);
	TerminalBuffer screen(Term::height, Term::width);
	screen.render(Cpu::box + DrawCpu(cpu));
	for (const bool watts : {true, false}) {
		Cpu::supports_watts = watts;
		screen.render(DrawCpu(cpu, false));
		const auto line = screen.extractLines().at(2);
		EXPECT_EQ(line.find("13.4W") != string::npos, watts) << line;
		EXPECT_TRUE(line.ends_with("││")) << line;
	}
}

//? Terminals that are too narrow for the normal layout, such as a phone in portrait, stack the boxes in one column
class NarrowLayoutTest : public CpuPowerTest {
protected:
	void SetUp() override {
		CpuPowerTest::SetUp();
		Cpu::got_sensors = Config::bools["check_temp"] = true;
		old_boxes = std::exchange(Config::strings["shown_boxes"], "cpu mem net proc");
	}

	void TearDown() override {
		Config::strings["shown_boxes"] = old_boxes;
		Term::width = 120;
		Term::height = 40;
		Draw::calcSizes();
		CpuPowerTest::TearDown();
	}

	static void Resize(int width, int height) {
		Term::width = width;
		Term::height = height;
		Draw::calcSizes();
	}

	static vector<Proc::proc_info> Processes(size_t count) {
		vector<Proc::proc_info> procs(count);
		for (size_t i = 0; i < count; i++) {
			procs[i].pid = 90000 + i;
			procs[i].name = "a-process-with-a-long-name";
			procs[i].cmd = procs[i].short_cmd = procs[i].name;
			procs[i].user = "somebody";
			procs[i].mem = 600 << 20;
			procs[i].cpu_p = 12.5;
		}
		Proc::numpids = count;
		return procs;
	}

	string old_boxes;
};

TEST_F(NarrowLayoutTest, BoxesFillTheTerminalWithoutOverlap) {
	for (const bool cpu_bottom : {false, true}) {
		Config::bools["cpu_bottom"] = cpu_bottom;
		for (const string boxes : {"cpu mem net proc", "cpu proc", "cpu mem net", "mem proc", "net proc", "cpu"}) {
			Config::strings["shown_boxes"] = boxes;
			for (int width = 36; width < 60; width++) {
				for (int height = 24; height <= 70; height++) {
					Resize(width, height);
					if (not Draw::narrow) continue;
					const auto where = fmt::format("{} at {}x{}", boxes, width, height);
					vector<int> used(height + 1, 0);
					const auto add = [&](const bool shown, const int x, const int y, const int box_width, const int box_height) {
						if (not shown) return;
						EXPECT_EQ(x, 1) << where;
						EXPECT_EQ(box_width, width) << where;
						for (int row = y; row < y + box_height; row++) {
							ASSERT_TRUE(row >= 1 and row <= height) << where;
							used[row]++;
						}
					};
					add(Cpu::shown, Cpu::x, Cpu::y, Cpu::width, Cpu::height);
					add(Mem::shown, Mem::x, Mem::y, Mem::width, Mem::height);
					add(Net::shown, Net::x, Net::y, Net::width, Net::height);
					add(Proc::shown, Proc::x, Proc::y, Proc::width, Proc::height);
					EXPECT_EQ(std::count(used.begin() + 1, used.end(), 1), height) << where;
					if (Proc::shown and height >= 26) EXPECT_GE(Proc::height, 14) << where;
				}
			}
		}
	}
	Config::bools["cpu_bottom"] = false;
}

TEST_F(NarrowLayoutTest, PhoneShowsCoresPowerFansMemoryAndProcesses) {
	const auto cpu = PowerInfo();
	const auto lines = DrawScreen(39, 36, cpu);
	const auto text = Join(lines);
	for (int core = 0; core < 16; core++)
		EXPECT_NE(text.find((core < 4 ? 'E' : 'P') + std::to_string(core) + ' '), string::npos) << core << '\n' << text;
	for (const string part : {"P-CPU", "E-CPU", "3.2 GHz", "2.1 GHz", "50°C", "PWR  CPU 13.4W", "SYS  135W", "Fan 4943 5335", "Load 1.5 1.2 1.0"})
		EXPECT_NE(text.find(part), string::npos) << part << '\n' << text;
	EXPECT_TRUE(Mem::shown);
	EXPECT_FALSE(Net::shown);
	EXPECT_TRUE(Proc::shown);

	//? The same terminal switches back when it gets wider
	Resize(120, 40);
	EXPECT_FALSE(Draw::narrow);
	EXPECT_TRUE(Net::shown);
}

TEST_F(NarrowLayoutTest, CpuBoxIsIntactInEverySize) {
	for (const bool clusters : {false, true}) {
		for (const auto& [p_cores, e_cores] : {std::pair{4, 4}, {12, 4}, {16, 8}, {64, 48}}) {
			SetHybridCores(p_cores, e_cores);
			Config::bools["show_power"] = Config::bools["show_fans"] = true;
			Config::bools["cpu_cluster_cores"] = clusters;
			const auto cpu = PowerInfo();
			for (int width = 36; width < 80; width++) {
				for (const int height : {24, 30, 36, 50, 70}) {
					const auto lines = DrawScreen(width, height, cpu);
					const auto text = fmt::format("{}x{} clusters {}\n", width, height, clusters) + Join(lines);
					ASSERT_TRUE(Draw::narrow) << text;
					const auto res = validator.Validate(lines);
					ASSERT_TRUE(res) << res.error << " in " << text;
					ASSERT_NE(text.find("Load"), string::npos) << text;
					if (not Cpu::show_cores or Shared::coreCount >= 100) continue;
					for (int core = 0; core < Shared::coreCount; core++) {
						//? Two digits can touch the graph or percentage
						const auto label = (core < e_cores ? 'E' : 'P') + std::to_string(core) + (core < 10 ? " " : "");
						ASSERT_NE(text.find(label), string::npos) << label << " is missing in " << text;
					}
				}
			}
		}
	}
}

//? The graphs of the wide layout are kept when the terminal gets narrow
TEST_F(NarrowLayoutTest, GraphsFromTheWideLayoutDoNotCoverTheMemory) {
	Config::bools["proc_cpu_graphs"] = true;
	const auto procs = Processes(5);
	Resize(120, 40);
	//? Long enough to fill the graphs
	for (int i = 0; i < 12; i++) Proc::draw(procs, true, false);
	ASSERT_FALSE(Proc::p_graphs.empty());
	Global::resized = true;
	Resize(39, 36);
	Global::resized = false;
	TerminalBuffer screen(36, 39);
	screen.render(Proc::draw(procs, true, false));
	EXPECT_EQ(Count(Join(screen.extractLines()), "600M"), 5u) << screen.dump();
	Proc::p_graphs.clear();
	Proc::p_counters.clear();
}

TEST_F(NarrowLayoutTest, ProcessRowsStayInsideTheBox) {
	const auto procs = Processes(100);
	for (const bool tree : {false, true}) {
		Config::bools["proc_tree"] = tree;
		for (int width = 36; width < 80; width++) {
			Resize(width, 36);
			TerminalBuffer screen(36, width + 20);
			Proc::redraw = true;
			screen.render(Proc::draw(procs, true, false));
			const auto all = screen.extractLines();
			const vector<string> lines(all.begin() + Proc::y - 1, all.end());
			const auto res = validator.Validate(lines);
			ASSERT_TRUE(res) << res.error << " at " << width << '\n' << Join(lines);
			EXPECT_NE(Join(lines).find("600M"), string::npos) << width << '\n' << Join(lines);
			EXPECT_NE(Join(lines).find("12.5"), string::npos) << width << '\n' << Join(lines);
			if (tree) continue;
			EXPECT_NE(Join(lines).find("90000 a-pro"), string::npos) << width << '\n' << Join(lines);
		}
	}
	Config::bools["proc_tree"] = false;
}

INSTANTIATE_TEST_SUITE_P(
	AppleSiliconConfigs,
	CpuDrawAppleSiliconConfigTest,
	::testing::ValuesIn(BuildAppleSiliconTestMatrix()),
	[](const testing::TestParamInfo<SiliconConfig>& info) {
		return SanitizeTestName(info.param.name);
	});

#endif

}  // namespace
