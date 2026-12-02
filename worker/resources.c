#ifdef __linux__
#define _DEFAULT_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "resources.h"

#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <limits.h>

#ifdef __linux__
#include <stdint.h>
#endif

#ifdef __APPLE__
#include <libproc.h>
#endif

#ifdef __APPLE__
#include <sys/types.h>
#include <sys/sysctl.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <mach/vm_statistics.h>
#endif

#ifdef __linux__

/*
 * Read cumulative CPU time, resident memory and page faults of a process.
 * CPU time is returned in nanoseconds.
 * Memory is returned in bytes.
 */
static int get_process_details(pid_t pid,
                               uint64_t *cpu_time_ns,
                               uint64_t *memory_bytes,
                               uint64_t *page_faults)
{
    char path[64];
    char buffer[4096];
    FILE *file;
    char *remaining;
    char *token;
    char *save_pointer;
    uint64_t user_ticks;
    uint64_t system_ticks;
    uint64_t minor_faults;
    uint64_t major_faults;
    uint64_t resident_pages;
    long ticks_per_second;
    long page_size;

    /* Read CPU time and page faults from /proc/<pid>/stat. */
    snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);

    file = fopen(path, "r");

    if (file == NULL)
    {
        return -1;
    }

    if (fgets(buffer, sizeof(buffer), file) == NULL)
    {
        fclose(file);
        return -1;
    }

    fclose(file);

    /*
     * The process name is enclosed in parentheses and can contain
     * spaces. Find its final closing parenthesis before tokenizing.
     */
    remaining = strrchr(buffer, ')');

    if (remaining == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    remaining++;

    token = strtok_r(remaining, " ", &save_pointer);

    for (int field = 3; field <= 15; field++)
    {
        if (token == NULL)
        {
            errno = EINVAL;
            return -1;
        }

        if (field == 10)
        {
            char *end;
            minor_faults = strtoull(token, &end, 10);

            if (*end != '\0')
            {
                errno = EINVAL;
                return -1;
            }
        }
        else if (field == 12)
        {
            char *end;
            major_faults = strtoull(token, &end, 10);

            if (*end != '\0')
            {
                errno = EINVAL;
                return -1;
            }
        }
        else if (field == 14)
        {
            char *end;
            user_ticks = strtoull(token, &end, 10);

            if (*end != '\0')
            {
                errno = EINVAL;
                return -1;
            }
        }
        else if (field == 15)
        {
            char *end;
            system_ticks = strtoull(token, &end, 10);

            if (*end != '\0')
            {
                errno = EINVAL;
                return -1;
            }
        }

        token = strtok_r(NULL, " ", &save_pointer);
    }

    *page_faults = minor_faults + major_faults;

    ticks_per_second = sysconf(_SC_CLK_TCK);

    if (ticks_per_second < 1)
    {
        return -1;
    }

    *cpu_time_ns =
        (user_ticks + system_ticks) * 1000000000ULL /
        (uint64_t)ticks_per_second;

    /* Read resident memory from /proc/<pid>/statm. */
    snprintf(path, sizeof(path), "/proc/%ld/statm", (long)pid);

    file = fopen(path, "r");

    if (file == NULL)
    {
        return -1;
    }

    unsigned long total_pages;

    if (fscanf(file, "%lu %lu", &total_pages, &resident_pages) != 2)
    {
        fclose(file);
        errno = EINVAL;
        return -1;
    }

    fclose(file);

    page_size = sysconf(_SC_PAGESIZE);

    if (page_size < 1)
    {
        return -1;
    }

    *memory_bytes = resident_pages * (uint64_t)page_size;

    return 0;
}

#endif
#ifdef __APPLE__

/*
 * Read cumulative CPU time, resident memory and page faults of a process.
 * CPU time is returned in nanoseconds.
 * Memory is returned in bytes.
 */
static int get_process_details(pid_t pid,
                               uint64_t *cpu_time_ns,
                               uint64_t *memory_bytes,
                               uint64_t *page_faults)
{
    struct proc_taskinfo task_info;

    int result = proc_pidinfo(pid,
                              PROC_PIDTASKINFO,
                              0,
                              &task_info,
                              sizeof(task_info));

    if (result != sizeof(task_info))
    {
        return -1;
    }

    *cpu_time_ns =
        task_info.pti_total_user +
        task_info.pti_total_system;

    *memory_bytes = task_info.pti_resident_size;

    struct rusage_info_v2 rusage;

    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&rusage) == 0 &&
        rusage.ri_phys_footprint > *memory_bytes)
    {
        *memory_bytes = rusage.ri_phys_footprint;
    }
    *page_faults = task_info.pti_faults;

    return 0;
}

#endif

int worker_get_process_usage(pid_t pid, worker_process_usage_t *usage)
{
    uint64_t cpu_time_ns;
    uint64_t memory_bytes;
    uint64_t page_faults;
    struct timespec current_time;
    double elapsed_seconds;
    uint64_t cpu_difference;

    if (pid <= 0 || usage == NULL)
    {
        errno = EINVAL;
        return -1;
    }

#if !defined(__linux__) && !defined(__APPLE__)
    errno = ENOTSUP;
    return -1;
#endif

    if (get_process_details(pid, &cpu_time_ns,
                            &memory_bytes, &page_faults) != 0)
    {
        return -1;
    }

    if (clock_gettime(CLOCK_MONOTONIC, &current_time) != 0)
    {
        return -1;
    }

    usage->memory_usage_mb =
        memory_bytes / (1024ULL * 1024ULL);

    usage->page_faults = page_faults;

    /*
     * The first sample establishes a baseline.
     * CPU percentage becomes meaningful from the second sample.
     */
    if (!usage->initialized)
    {
        usage->previous_cpu_time_ns = cpu_time_ns;
        usage->previous_sample_time = current_time;
        usage->cpu_usage_percent = 0.0;
        usage->initialized = 1;

        return 0;
    }

    elapsed_seconds =
        (double)(current_time.tv_sec - usage->previous_sample_time.tv_sec) +
        (double)(current_time.tv_nsec - usage->previous_sample_time.tv_nsec)
            / 1000000000.0;

    if (elapsed_seconds <= 0.0 ||
        cpu_time_ns < usage->previous_cpu_time_ns)
    {
        usage->previous_cpu_time_ns = cpu_time_ns;
        usage->previous_sample_time = current_time;
        usage->cpu_usage_percent = 0.0;

        return 0;
    }

    cpu_difference = cpu_time_ns - usage->previous_cpu_time_ns;

    usage->cpu_usage_percent =
        ((double)cpu_difference / 1000000000.0) /
        elapsed_seconds * 100.0;

    usage->previous_cpu_time_ns = cpu_time_ns;
    usage->previous_sample_time = current_time;

    return 0;
}

int worker_get_resources(worker_resources_t *resources)
{
    long cores;
    uint64_t ram_bytes;
    uint64_t available_bytes;

    if (resources == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    /* Detect the number of online CPU cores. */
    cores = sysconf(_SC_NPROCESSORS_ONLN);

    if (cores < 1)
    {
        return -1;
    }

    resources->total_cores = (int)cores;

#ifdef __linux__

    /* Linux: detect total physical RAM. */
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);

    if (pages < 1 || page_size < 1)
    {
        return -1;
    }

    ram_bytes = (uint64_t)pages * (uint64_t)page_size;

    /* Linux: estimate available physical RAM. */
    long available_pages = sysconf(_SC_AVPHYS_PAGES);

    if (available_pages < 0)
    {
        return -1;
    }

    available_bytes = (uint64_t)available_pages * (uint64_t)page_size;

#elif defined(__APPLE__)

    /* macOS: detect total physical RAM using sysctl(). */
    size_t size = sizeof(ram_bytes);

    if (sysctlbyname("hw.memsize", &ram_bytes, &size, NULL, 0) != 0)
    {
        return -1;
    }

    /* macOS: obtain virtual memory statistics. */
    vm_statistics64_data_t vm_stats;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    vm_size_t page_size;

    if (host_page_size(mach_host_self(), &page_size) != KERN_SUCCESS)
    {
        return -1;
    }

    if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                          (host_info64_t)&vm_stats, &count) != KERN_SUCCESS)
    {
        return -1;
    }

    uint64_t available_pages =
        (uint64_t)vm_stats.free_count +
        (uint64_t)vm_stats.inactive_count +
        (uint64_t)vm_stats.speculative_count;

    available_bytes = available_pages * (uint64_t)page_size;

#else

    errno = ENOTSUP;
    return -1;

#endif

    resources->total_ram_mb = ram_bytes / (1024ULL * 1024ULL);
    resources->available_ram_mb = available_bytes / (1024ULL * 1024ULL);
    /* Detect system load averages for the last 1, 5 and 15 minutes. */
    double load_averages[3];

    if (getloadavg(load_averages, 3) != 3)
    {
        return -1;
    }

    resources->load_avg_1min = load_averages[0];
    resources->load_avg_5min = load_averages[1];
    resources->load_avg_15min = load_averages[2];

    resources->normalized_load_1min = resources->load_avg_1min / resources->total_cores;

    resources->normalized_load_5min = resources->load_avg_5min / resources->total_cores;

    resources->normalized_load_15min = resources->load_avg_15min / resources->total_cores;
    return 0;
}
