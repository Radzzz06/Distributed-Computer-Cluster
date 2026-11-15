#ifdef __linux__
#define _DEFAULT_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "resources.h"

#include <errno.h>
#include <unistd.h>
#include <stdlib.h>

#ifdef __APPLE__
#include <sys/types.h>
#include <sys/sysctl.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <mach/vm_statistics.h>
#endif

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