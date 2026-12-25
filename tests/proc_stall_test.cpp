// SPDX-License-Identifier: Apache-2.0

//? macOS makes process queries wait, without a timeout, while a process they touch is in the middle of exec.
//? These tests replace the system calls with versions that can be held, and check that Proc::collect() never waits for them.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <future>
#include <mutex>
#include <optional>
#include <thread>
#include <time.h>

#include <dlfcn.h>
#include <libproc.h>
#include <spawn.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "btop_config.hpp"
#include "btop_shared.hpp"

using namespace std::chrono_literals;

extern char** environ;

namespace Shared {
	extern long clkTck, arg_max;
	extern double machTck;
}

namespace Proc {
	extern vector<proc_info> current_procs;
}

namespace {
	//* Holds system calls until released, and counts how many are being held
	class Gate {
		std::mutex mtx;
		std::condition_variable changed;
		bool hold_list = false;
		pid_t hold_pid = 0;
		int waiting = 0;
		int most_waiting = 0;

		void wait_while(auto held) {
			std::unique_lock lock {mtx};
			if (not held()) return;
			most_waiting = std::max(most_waiting, ++waiting);
			changed.notify_all();
			changed.wait(lock, [&] { return not held(); });
			--waiting;
			changed.notify_all();
		}

	public:
		void pass_list() { wait_while([this] { return hold_list; }); }
		void pass_pid(pid_t pid) { wait_while([this, pid] { return hold_pid != 0 and hold_pid == pid; }); }

		void close_list() {
			std::lock_guard lock {mtx};
			hold_list = true;
			most_waiting = 0;
		}
		void close_pid(pid_t pid) {
			std::lock_guard lock {mtx};
			hold_pid = pid;
			most_waiting = 0;
		}
		void open() {
			std::lock_guard lock {mtx};
			hold_list = false;
			hold_pid = 0;
			changed.notify_all();
		}
		int most_held() {
			std::lock_guard lock {mtx};
			return most_waiting;
		}
	};

	Gate gate;

	//* These processes report that they always use half a core, without doing so
	std::atomic<pid_t> half_core[2] {};
	constexpr double HALF_CORE = 50.0;

	template <typename Function>
	Function* system_function(const char* name) {
		return reinterpret_cast<Function*>(dlsym(RTLD_NEXT, name));
	}
}

//? Defined in the executable, so the collector links to these instead of the ones in libSystem
extern "C" int sysctl(int* name, u_int namelen, void* oldp, size_t* oldlenp, void* newp, size_t newlen) {
	static auto* const real = system_function<decltype(sysctl)>("sysctl");
	if (namelen >= 3 and name[0] == CTL_KERN and name[1] == KERN_PROC and name[2] == KERN_PROC_ALL) gate.pass_list();
	if (namelen >= 3 and name[0] == CTL_KERN and name[1] == KERN_PROCARGS2) gate.pass_pid(name[2]);
	return real(name, namelen, oldp, oldlenp, newp, newlen);
}

extern "C" int proc_pidinfo(int pid, int flavor, uint64_t arg, void* buffer, int buffersize) {
	static auto* const real = system_function<decltype(proc_pidinfo)>("proc_pidinfo");
	gate.pass_pid(pid);
	const int result = real(pid, flavor, arg, buffer, buffersize);
	if (flavor == PROC_PIDTASKINFO and result == sizeof(proc_taskinfo) and (pid == half_core[0] or pid == half_core[1])) {
		auto* const task = static_cast<proc_taskinfo*>(buffer);
		task->pti_total_user = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 2;
		task->pti_total_system = 0;
	}
	return result;
}

extern "C" int proc_pidpath(int pid, void* buffer, uint32_t buffersize) {
	static auto* const real = system_function<decltype(proc_pidpath)>("proc_pidpath");
	gate.pass_pid(pid);
	return real(pid, buffer, buffersize);
}

extern "C" int proc_pid_rusage(int pid, int flavor, rusage_info_t* buffer) {
	static auto* const real = system_function<decltype(proc_pid_rusage)>("proc_pid_rusage");
	gate.pass_pid(pid);
	return real(pid, flavor, buffer);
}

namespace {
	class Child {
		pid_t child = 0;

	public:
		Child() {
			const char* argv[] = {"/bin/sleep", "120", nullptr};
			if (posix_spawn(&child, argv[0], nullptr, nullptr, const_cast<char**>(argv), environ) != 0) child = 0;
		}
		~Child() {
			if (child == 0) return;
			kill(child, SIGKILL);
			waitpid(child, nullptr, 0);
		}
		Child(const Child&) = delete;
		Child& operator=(const Child&) = delete;
		pid_t pid() const { return child; }
	};

	using Procs = std::vector<Proc::proc_info>;

	const Proc::proc_info* find(const Procs& procs, pid_t pid) {
		auto it = std::ranges::find(procs, static_cast<size_t>(pid), &Proc::proc_info::pid);
		return it == procs.end() ? nullptr : &*it;
	}

	//* Runs one collection, or returns nothing if it is still waiting long before the watchdog would step in
	std::optional<Procs> collect(bool no_update = false) {
		auto result = std::async(std::launch::async, [no_update] { return Proc::collect(no_update); });
		if (result.wait_for(5s) == std::future_status::timeout) {
			gate.open();
			result.wait();
			return std::nullopt;
		}
		return result.get();
	}

	//* Collects until the list satisfies a condition
	std::optional<Procs> collect_until(auto condition) {
		const auto deadline = std::chrono::steady_clock::now() + 20s;
		while (std::chrono::steady_clock::now() < deadline) {
			auto procs = collect();
			if (not procs) return std::nullopt;
			if (condition(*procs)) return procs;
			std::this_thread::sleep_for(10ms);
		}
		return std::nullopt;
	}

	class ProcStallTest : public testing::Test {
	protected:
		void SetUp() override {
			Shared::coreCount = sysconf(_SC_NPROCESSORS_ONLN);
			Shared::clkTck = sysconf(_SC_CLK_TCK);
			Shared::arg_max = sysconf(_SC_ARG_MAX);
			Shared::machTck = 1;
			Config::set("proc_sorting", std::string {"pid"});
			Config::set("proc_filter", std::string {});
			Config::set("proc_tree", false);
			Config::set("proc_aggregate", false);
			Config::set("proc_per_core", false);
			Config::set("pause_proc_list", false);
			Config::set("show_detailed", false);
		}

		void TearDown() override {
			gate.open();
			half_core[0] = half_core[1] = 0;
		}
	};
}

TEST_F(ProcStallTest, KeepsThePreviousListWhileTheProcessListIsHeld) {
	const Child before;
	ASSERT_TRUE(collect_until([&](const Procs& procs) { return find(procs, before.pid()); }));

	gate.close_list();
	const Child during;
	for (int i = 0; i < 5; i++) {
		auto procs = collect();
		ASSERT_TRUE(procs) << "collect() waited for the process list";
		EXPECT_TRUE(find(*procs, before.pid()));
		EXPECT_FALSE(find(*procs, during.pid()));
	}
	EXPECT_EQ(gate.most_held(), 1) << "a held request must not be joined by more";

	gate.open();
	EXPECT_TRUE(collect_until([&](const Procs& procs) { return find(procs, during.pid()); }));
}

TEST_F(ProcStallTest, KeepsThePreviousListWhileOneProcessIsHeld) {
	const Child held;
	ASSERT_TRUE(collect_until([&](const Procs& procs) { return find(procs, held.pid()); }));

	gate.close_pid(held.pid());
	const Child during;
	for (int i = 0; i < 5; i++) {
		auto procs = collect();
		ASSERT_TRUE(procs) << "collect() waited for a single process";
		EXPECT_TRUE(find(*procs, held.pid()));
	}
	EXPECT_EQ(gate.most_held(), 1);

	gate.open();
	EXPECT_TRUE(collect_until([&](const Procs& procs) { return find(procs, during.pid()); }));
}

TEST_F(ProcStallTest, StartsWithAnEmptyTreeWhenTheFirstListIsHeld) {
	//? Let any request left by another test finish first
	const Child settled;
	ASSERT_TRUE(collect_until([&](const Procs& procs) { return find(procs, settled.pid()); }));
	Proc::current_procs.clear();
	Config::set("proc_tree", true);

	gate.close_list();
	auto procs = collect();
	ASSERT_TRUE(procs) << "collect() waited for the process list";
	EXPECT_TRUE(procs->empty());

	gate.open();
	EXPECT_TRUE(collect_until([&](const Procs& list) { return find(list, settled.pid()); }));
}

TEST_F(ProcStallTest, TreeTotalsDoNotGrowWhileHeld) {
	Config::set("proc_tree", true);
	Config::set("proc_aggregate", true);
	const Child child;
	auto before = collect_until([&](const Procs& procs) { return find(procs, child.pid()); });
	ASSERT_TRUE(before);
	const auto* parent = find(*before, getpid());
	ASSERT_TRUE(parent);
	ASSERT_GT(parent->threads, find(*before, child.pid())->threads) << "the parent must include its child";

	gate.close_list();
	for (int i = 0; i < 3; i++) {
		auto procs = collect();
		ASSERT_TRUE(procs) << "collect() waited for the process list";
		const auto* now = find(*procs, getpid());
		ASSERT_TRUE(now);
		EXPECT_EQ(now->threads, parent->threads);
		EXPECT_EQ(now->mem, parent->mem);
	}
}

TEST_F(ProcStallTest, OpensDetailsWhileThatProcessIsHeld) {
	const Child child;
	ASSERT_TRUE(collect_until([&](const Procs& procs) { return find(procs, child.pid()); }));

	gate.close_pid(child.pid());
	Config::set("show_detailed", true);
	Config::set("detailed_pid", static_cast<int>(child.pid()));
	ASSERT_TRUE(collect(true)) << "opening the details waited for the process";
	EXPECT_EQ(Proc::detailed.last_pid, static_cast<size_t>(child.pid()));
	EXPECT_EQ(Proc::detailed.entry.name, "sleep");
	EXPECT_FALSE(Proc::detailed.io_read.empty());
}

TEST_F(ProcStallTest, KeepsThePreviousListWhileANewProcessIsHeld) {
	const Child before;
	ASSERT_TRUE(collect_until([&](const Procs& procs) { return find(procs, before.pid()); }));

	const Child added;
	gate.close_pid(added.pid());
	for (int i = 0; i < 3; i++) {
		auto procs = collect();
		ASSERT_TRUE(procs) << "collect() waited for the name of a new process";
		EXPECT_TRUE(find(*procs, before.pid()));
		EXPECT_FALSE(find(*procs, added.pid()));
	}

	gate.open();
	auto procs = collect_until([&](const Procs& list) { return find(list, added.pid()); });
	ASSERT_TRUE(procs);
	EXPECT_EQ(find(*procs, added.pid())->name, "sleep");
}

//? One of the two is read before the other, so holding each in turn covers both what is read before a wait and after it
TEST_F(ProcStallTest, CpuUsageStaysRightWhenOneProcessWasHeld) {
	Config::set("proc_per_core", true);
	const Child first, second;
	half_core[0] = first.pid();
	half_core[1] = second.pid();
	ASSERT_TRUE(collect_until([&](const Procs& procs) { return find(procs, first.pid()) and find(procs, second.pid()); }));

	for (const pid_t held : {first.pid(), second.pid()}) {
		std::this_thread::sleep_for(300ms);
		ASSERT_TRUE(collect());
		std::this_thread::sleep_for(300ms);
		gate.close_pid(held);
		ASSERT_TRUE(collect()) << "collect() waited for a single process";
		std::this_thread::sleep_for(1500ms);
		gate.open();
		for (int i = 0; i < 4; i++) {
			std::this_thread::sleep_for(300ms);
			auto procs = collect();
			ASSERT_TRUE(procs);
			for (const pid_t pid : {first.pid(), second.pid()}) {
				const auto* proc = find(*procs, pid);
				ASSERT_TRUE(proc);
				EXPECT_NEAR(proc->cpu_p, HALF_CORE, 20.0) << (pid == held ? "the held process" : "the other process") << ", update " << i;
			}
		}
	}
}
