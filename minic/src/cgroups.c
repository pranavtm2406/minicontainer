#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include "cgroups.h"

#define CGROUP_DIR "/sys/fs/cgroup/minic"

int setup_cgroups(const char *container_id, const char *mem_limit, const char *pid_limit) {
    char cgroup_dir[512];
    snprintf(cgroup_dir, sizeof(cgroup_dir), "%s/%s", CGROUP_DIR, container_id);

    // 1. Create cgroup directory
    // Enable controllers in root if possible (requires being root and in root cgroup)
    // We try to write "+memory +pids" to /sys/fs/cgroup/cgroup.subtree_control
    int fd_sub = open("/sys/fs/cgroup/cgroup.subtree_control", O_WRONLY);
    if (fd_sub != -1) {
        write(fd_sub, "+memory +pids", 13);
        close(fd_sub);
    }
    
    // Ensure base dir exists
    if (mkdir(CGROUP_DIR, 0755) != 0 && errno != EEXIST) {
        perror("mkdir cgroup base");
        return -1;
    }
    
    // Enable controllers in minic base dir so children can use them
    // We need to write "+memory +pids" to /sys/fs/cgroup/minic/cgroup.subtree_control
    // This allows the LEAF nodes (ctr-XXX) to have limits.
    // Note: You can only enable controllers in a cgroup if it has no processes!
    // Since we just created it (or it exists), we hope it has no processes directly in it (only in children).
    char sub_path[512];
    snprintf(sub_path, sizeof(sub_path), "%s/cgroup.subtree_control", CGROUP_DIR);
    fd_sub = open(sub_path, O_WRONLY);
    if (fd_sub != -1) {
        write(fd_sub, "+memory +pids", 13);
        close(fd_sub);
    } else {
        // If we can't open it, maybe it's not a v2 mount or we are not root?
        // But we continue.
    }

    if (mkdir(cgroup_dir, 0755) != 0 && errno != EEXIST) {
        perror("mkdir cgroup container");
        return -1;
    }

    // 2. Set limits if provided
    if (mem_limit) {
        char path[512];
        snprintf(path, sizeof(path), "%s/memory.max", cgroup_dir);
        int fd = open(path, O_WRONLY);
        if (fd != -1) {
            if (write(fd, mem_limit, strlen(mem_limit)) == -1) {
                perror("write memory.max");
                close(fd);
                return -1;
            }
            close(fd);
        } else {
            // Only report if it's not ENOENT (expected if controller disabled)
            if (errno != ENOENT) {
                 perror("open memory.max");
            }
        }
    }

    if (pid_limit) {
        char path[512];
        snprintf(path, sizeof(path), "%s/pids.max", cgroup_dir);
        int fd = open(path, O_WRONLY);
        if (fd != -1) {
            if (write(fd, pid_limit, strlen(pid_limit)) == -1) {
                perror("write pids.max");
                close(fd);
                return -1;
            }
            close(fd);
        } else {
            perror("open pids.max");
        }
    }

    return 0;
}

int add_to_cgroup(const char *container_id, pid_t pid) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/cgroup.procs", CGROUP_DIR, container_id);
    
    int fd = open(path, O_WRONLY);
    if (fd == -1) {
        perror("open cgroup.procs");
        return -1;
    }

    char pid_str[32];
    snprintf(pid_str, sizeof(pid_str), "%d", pid);

    if (write(fd, pid_str, strlen(pid_str)) == -1) {
        perror("write cgroup.procs");
        close(fd);
        return -1;
    }
    
    close(fd);
    return 0;
}

int cleanup_cgroups(const char *container_id) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", CGROUP_DIR, container_id);
    if (rmdir(path) != 0) {
        // perror("rmdir cgroup"); 
        return -1;
    }
    return 0;
}
