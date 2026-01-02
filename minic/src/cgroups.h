#ifndef CGROUPS_H
#define CGROUPS_H

#include <sys/types.h>

int setup_cgroups(const char *container_id, const char *mem_limit, const char *pid_limit);
int add_to_cgroup(const char *container_id, pid_t pid);
int cleanup_cgroups(const char *container_id);

#endif
