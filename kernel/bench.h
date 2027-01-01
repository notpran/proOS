#ifndef BENCH_H
#define BENCH_H

/* Run the built-in OS micro-benchmarks. "args" is empty for all sections or
 * one of: cpu, ram, disk, net, threads. Results are printed to the console. */
void bench_run(const char *args);

#endif
