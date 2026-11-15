#define _POSIX_C_SOURCE 200809L

#include "resources.h"

#include <errno.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

int worker_get_resources(worker_resources_t *resources)
{
    long cores;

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

    uint64_t ram_bytes;

#ifdef __linux__

    /* Linux: obtain physical RAM using sysconf(). */
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);

    if (pages < 1 || page_size < 1)
    {
        return -1;
    }

    ram_bytes = (uint64_t)pages * (uint64_t)page_size;

#elif defined(__APPLE__)

    /* macOS: obtain physical RAM using sysctl(). */
    size_t size = sizeof(ram_bytes);

    if (sysctlbyname("hw.memsize", &ram_bytes, &size, NULL, 0) != 0)
    {
        return -1;
    }

#else

    /* This implementation currently supports Linux and macOS. */
    errno = ENOTSUP;
    return -1;

#endif

    resources->total_ram_mb = ram_bytes / (1024ULL * 1024ULL);

    return 0;
}