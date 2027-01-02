#pragma once

namespace rime {

// Task scheduling strategy for generated runtimes.
enum class SchedulerMode {
    Pthread,      // One OS thread per spawned task.
    Cooperative,  // Deterministic single-threaded cooperative executor.
    Workers,      // Bounded worker pool (M:N) cooperative executor.
};

} // namespace rime
