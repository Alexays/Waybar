#include <spdlog/spdlog.h>
// clang-format off
#include <sys/types.h>
#include <sys/sysctl.h>
// clang-format on
#include <unistd.h>  // sysconf

#include <cmath>    // NAN
#include <cstdlib>  // malloc
#include <vector>

#include "modules/cpu_usage.hpp"
#include "util/scope_guard.hpp"

#if defined(__NetBSD__) || defined(__OpenBSD__)
#include <sys/sched.h>
#else
#include <sys/resource.h>
#endif

#if defined(__NetBSD__)
typedef uint64_t cp_time_t;
#else
typedef long cp_time_t;
#endif
#if defined(__NetBSD__) || defined(__OpenBSD__)
typedef uint64_t pcp_time_t;
#else
typedef long pcp_time_t;
#endif

std::vector<std::tuple<size_t, size_t>> waybar::modules::CpuUsage::parseCpuinfo() {
  cp_time_t sum_cp_time[CPUSTATES];
  size_t sum_sz = sizeof(sum_cp_time);
#if !defined(__NetBSD__) && !defined(__OpenBSD__)
  // FreeBSD / HardenedBSD / DragonFly.
  // kern.cp_times has one slot per CPU id up to kern.smp.maxid, which can be
  // more than hw.ncpu (e.g. SMT disabled leaves gaps in the CPU ids), so a
  // buffer sized from ncpu is too small and sysctl fails with ENOMEM.
  // Ask the kernel for the size instead and skip the unused slots.
  if (sysctlbyname("kern.cp_time", sum_cp_time, &sum_sz, NULL, 0)) {
    throw std::runtime_error("sysctl kern.cp_time failed");
  }
  size_t all_sz = 0;
  if (sysctlbyname("kern.cp_times", NULL, &all_sz, NULL, 0)) {
    throw std::runtime_error("sysctl kern.cp_times failed");
  }
  std::vector<pcp_time_t> all(all_sz / sizeof(pcp_time_t) + CPUSTATES);
  all_sz = all.size() * sizeof(pcp_time_t);
  if (sysctlbyname("kern.cp_times", all.data(), &all_sz, NULL, 0)) {
    throw std::runtime_error("sysctl kern.cp_times failed");
  }
  std::vector<std::tuple<size_t, size_t>> cpuinfo;
  pcp_time_t sum_total = 0;
  for (int state = 0; state < CPUSTATES; state++) {
    sum_total += sum_cp_time[state];
  }
  cpuinfo.emplace_back(sum_cp_time[CP_IDLE], sum_total);
  size_t slots = all_sz / (CPUSTATES * sizeof(pcp_time_t));
  for (size_t i = 0; i < slots; i++) {
    pcp_time_t *slot = &all[i * CPUSTATES], slot_total = 0;
    for (int state = 0; state < CPUSTATES; state++) {
      slot_total += slot[state];
    }
    if (slot_total == 0) {
      continue;  // CPU id not in use
    }
    cpuinfo.emplace_back(slot[CP_IDLE], slot_total);
  }
  return cpuinfo;
#else
  int ncpu = sysconf(_SC_NPROCESSORS_CONF);
  size_t sz = CPUSTATES * (ncpu + 1) * sizeof(pcp_time_t);
  pcp_time_t *cp_time = static_cast<pcp_time_t*>(malloc(sz)), *pcp_time = cp_time;
  waybar::util::ScopeGuard cp_time_deleter([cp_time]() {
    if (cp_time) {
      free(cp_time);
    }
  });
#if defined(__NetBSD__)
  int mib[] = {
      CTL_KERN,
      KERN_CP_TIME,
  };
  if (sysctl(mib, sizeof(mib) / sizeof(mib[0]), sum_cp_time, &sum_sz, NULL, 0)) {
    throw std::runtime_error("sysctl kern.cp_time failed");
  }
  for (int state = 0; state < CPUSTATES; state++) {
    cp_time[state] = sum_cp_time[state];
  }
  pcp_time += CPUSTATES;
  if (sysctl(mib, sizeof(mib) / sizeof(mib[0]), pcp_time, &sz, NULL, 0)) {
    throw std::runtime_error("sysctl kern.cp_time failed");
  }
#elif defined(__OpenBSD__)
  {
    int mib[] = {
        CTL_KERN,
        KERN_CPTIME,
    };
    if (sysctl(mib, sizeof(mib) / sizeof(mib[0]), sum_cp_time, &sum_sz, NULL, 0)) {
      throw std::runtime_error("sysctl kern.cp_time failed");
    }
  }
  for (int state = 0; state < CPUSTATES; state++) {
    cp_time[state] = sum_cp_time[state];
  }
  pcp_time = cp_time;
  sz /= ncpu + 1;
  {
    int mib[] = {
        CTL_KERN,
        KERN_CPTIME2,
        0,
    };
    for (int cpu = 0; cpu < ncpu; cpu++) {
      mib[2] = cpu;
      pcp_time += CPUSTATES;
      if (sysctl(mib, sizeof(mib) / sizeof(mib[0]), pcp_time, &sz, NULL, 0)) {
        throw std::runtime_error("sysctl kern.cp_time2 failed");
      }
    }
  }
#endif
  std::vector<std::tuple<size_t, size_t>> cpuinfo;
  for (int cpu = 0; cpu < ncpu + 1; cpu++) {
    pcp_time_t total = 0, *single_cp_time = &cp_time[cpu * CPUSTATES];
    for (int state = 0; state < CPUSTATES; state++) {
      total += single_cp_time[state];
    }
    cpuinfo.emplace_back(single_cp_time[CP_IDLE], total);
  }
  return cpuinfo;
#endif
}
