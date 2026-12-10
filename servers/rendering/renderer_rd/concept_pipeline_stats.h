/**************************************************************************/
/*  concept_pipeline_stats.h                                              */
/**************************************************************************/
/* Concept Engine: how long rendering waited for pipelines to compile.     */
/* Counted only when a draw has to stop for a pipeline that isn't ready    */
/* (PipelineHashMapRD::get_pipeline with p_wait_for_compilation): the      */
/* stalls a player sees as hitches. Read by main/concept_tools (/perf).    */
/**************************************************************************/

#pragma once

// Debug and editor builds only: a release template neither counts stalls nor pays for the timing (the only reader,
// main/concept_tools, is debug-only too). Header-only and free of engine headers, because pipeline_hash_map_rd.h
// includes it and that header is included all over the renderer.
#ifdef DEBUG_ENABLED

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

struct ConceptPipelineStats {
	static inline std::atomic<uint64_t> stalls{ 0 };
	static inline std::atomic<uint64_t> stall_usec{ 0 };
	static inline std::atomic<uint64_t> worst_usec{ 0 };

	// The main thread's process frame, mirrored here once a frame by ConceptTools::iteration(). A stall happens on
	// the render or a compile thread, which must not read Engine's plain counter while the main thread writes it.
	static inline std::atomic<uint64_t> frame{ 0 };

	// The first stalls of a run with the process frame each happened on (so loading can be told from play).
	static constexpr size_t LOG_MAX = 2048;
	struct Entry {
		uint64_t frame;
		uint64_t usec;
	};
	static inline std::mutex log_mutex;
	static inline std::vector<Entry> log;

	static void set_frame(uint64_t p_frame) {
		frame.store(p_frame, std::memory_order_relaxed);
	}

	// steady_clock rather than OS::get_ticks_usec(), so this header needs no engine includes.
	static uint64_t now_usec() {
		return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	// PipelineHashMapRD::get_pipeline: a draw waited from p_begin_usec (now_usec()) until now.
	static void add_stall_since(uint64_t p_begin_usec) {
		const uint64_t usec = now_usec() - p_begin_usec;
		{
			std::lock_guard<std::mutex> lock(log_mutex);
			if (log.size() < LOG_MAX) {
				log.push_back({ frame.load(std::memory_order_relaxed), usec });
			}
		}
		stalls.fetch_add(1, std::memory_order_relaxed);
		stall_usec.fetch_add(usec, std::memory_order_relaxed);
		uint64_t worst = worst_usec.load(std::memory_order_relaxed);
		while (usec > worst && !worst_usec.compare_exchange_weak(worst, usec, std::memory_order_relaxed)) {
		}
	}

	static std::vector<Entry> copy_log() {
		std::lock_guard<std::mutex> lock(log_mutex);
		return log;
	}
};

#endif // DEBUG_ENABLED
