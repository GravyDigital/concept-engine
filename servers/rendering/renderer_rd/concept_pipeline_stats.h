/**************************************************************************/
/*  concept_pipeline_stats.h                                              */
/**************************************************************************/
/* Concept Engine: how long rendering waited for pipelines to compile.     */
/* Counted only when a draw has to stop for a pipeline that isn't ready    */
/* (PipelineHashMapRD::get_pipeline with p_wait_for_compilation): the      */
/* stalls a player sees as hitches. Read by main/concept_tools (/perf).    */
/**************************************************************************/

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

struct ConceptPipelineStats {
	static inline std::atomic<uint64_t> stalls{ 0 };
	static inline std::atomic<uint64_t> stall_usec{ 0 };
	static inline std::atomic<uint64_t> worst_usec{ 0 };

	// The first stalls of a run with the process frame each happened on (so loading can be told from play).
	static constexpr size_t LOG_MAX = 2048;
	struct Entry {
		uint64_t frame;
		uint64_t usec;
	};
	static inline std::mutex log_mutex;
	static inline std::vector<Entry> log;

	static void add_stall(uint64_t p_usec, uint64_t p_frame) {
		{
			std::lock_guard<std::mutex> lock(log_mutex);
			if (log.size() < LOG_MAX) {
				log.push_back({ p_frame, p_usec });
			}
		}
		stalls.fetch_add(1, std::memory_order_relaxed);
		stall_usec.fetch_add(p_usec, std::memory_order_relaxed);
		uint64_t worst = worst_usec.load(std::memory_order_relaxed);
		while (p_usec > worst && !worst_usec.compare_exchange_weak(worst, p_usec, std::memory_order_relaxed)) {
		}
	}
};
