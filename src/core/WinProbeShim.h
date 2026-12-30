#pragma once
// Non-Windows stand-ins for the memory/IO counters used by the measurement probes: they report zero.
#include <cstddef>

struct PROCESS_MEMORY_COUNTERS { unsigned long cb; unsigned long PageFaultCount; std::size_t WorkingSetSize; std::size_t PrivateUsage; };
using PROCESS_MEMORY_COUNTERS_EX = PROCESS_MEMORY_COUNTERS;
struct IO_COUNTERS { unsigned long long ReadTransferCount; unsigned long long WriteTransferCount; };

inline void* GetCurrentProcess() { return nullptr; }
inline bool GetProcessMemoryInfo(void*, PROCESS_MEMORY_COUNTERS*, unsigned long) { return false; }
inline bool K32GetProcessMemoryInfo(void*, PROCESS_MEMORY_COUNTERS*, unsigned long) { return false; }
inline bool K32EmptyWorkingSet(void*) { return false; }
inline bool GetProcessIoCounters(void*, IO_COUNTERS*) { return false; }
