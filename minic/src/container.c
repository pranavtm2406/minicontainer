#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/sysmacros.h>
#include "container.h"

// Declaration for pivot_root syscall wrapper
static int pivot_root(const char *new_root, const char *put_old) {
    return syscall(SYS_pivot_root, new_root, put_old);
}

void log_debug(const char *msg) {
    printf("[Container] %s\n", msg);
    fflush(stdout);
}

int container_start(void *arg) {
    struct child_config *config = (struct child_config *)arg;

    printf("[Container] Inside child process (PID: %d)\n", getpid());
    fflush(stdout);

    // 1. Setup Filesystem Isolation
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
        perror("mount / private");
        return -1;
    }
    log_debug("Filesystem isolation done");

    // 2. Mount sysfs
    umount2("/sys", MNT_DETACH); 
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) != 0) {
        perror("mount sysfs temp");
    }
    log_debug("Sysfs mounted");

    // 3. Wait for Parent
    char buf[2];
    if (read(config->pipe_fd, buf, 2) != 2) {
        perror("read pipe");
        return -1;
    }
    close(config->pipe_fd);
    log_debug("Sync with parent done");

    // Configure Network
    system("ip link set lo up");
    
    // Find network interface
    DIR *d;
    struct dirent *dir;
    char iface_name[256] = {0};
    
    d = opendir("/sys/class/net");
    if (d) {
        while ((dir = readdir(d)) != NULL) {
            if (strcmp(dir->d_name, ".") == 0 || strcmp(dir->d_name, "..") == 0) continue;
            if (strcmp(dir->d_name, "lo") == 0) continue;
            strncpy(iface_name, dir->d_name, sizeof(iface_name) - 1);
            break;
        }
        closedir(d);
    }
    
    if (iface_name[0]) {
        printf("[Container] Found interface: %s\n", iface_name);
        fflush(stdout);
        
        if (strcmp(iface_name, "eth0") != 0) {
            char cmd[512];
            snprintf(cmd, sizeof(cmd), "ip link set %s name eth0", iface_name);
            if (system(cmd) != 0) log_debug("Warning: ip link rename failed");
        }
        system("ip link set eth0 up");
        
        int ip_suffix = 2;
        if (strncmp(config->id, "ctr-", 4) == 0) {
            ip_suffix = atoi(config->id + 4) % 250 + 2; 
        }
        
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "ip addr add 10.0.0.%d/24 dev eth0", ip_suffix);
        system(cmd);
        system("ip route add default via 10.0.0.1");
    } else {
        log_debug("Warning: No network interface found.");
    }
    log_debug("Network config done");

    // 4. Setup Hostname
    if (sethostname(config->hostname, strlen(config->hostname)) != 0) {
        perror("sethostname");
    }
    log_debug("Hostname set");

    // --- OverlayFS ---
    char workdir[1024];
    char upperdir[1024];
    char mergeddir[1024];
    
    char base_dir[1024];
    strncpy(base_dir, config->rootfs, sizeof(base_dir)-1);
    char *last_slash = strrchr(base_dir, '/');
    if (last_slash) *last_slash = '\0'; 
    
    snprintf(upperdir, sizeof(upperdir), "%s/upper", base_dir);
    snprintf(workdir, sizeof(workdir), "%s/work", base_dir);
    snprintf(mergeddir, sizeof(mergeddir), "%s/merged", base_dir);
    
    mkdir(mergeddir, 0777);

    char mount_opts[4096];
    snprintf(mount_opts, sizeof(mount_opts), "lowerdir=%s,upperdir=%s,workdir=%s", config->rootfs, upperdir, workdir);
    
    log_debug("Mounting OverlayFS...");
    if (mount("overlay", mergeddir, "overlay", 0, mount_opts) != 0) {
        perror("mount overlay");
        return -1;
    }
    log_debug("OverlayFS mounted");
    
    char *new_root = mergeddir;

    if (mount(new_root, new_root, NULL, MS_BIND | MS_REC, NULL) != 0) {
        perror("mount bind new_root");
        return -1;
    }

    char old_root_path[1024];
    snprintf(old_root_path, sizeof(old_root_path), "%s/old_root", new_root);
    mkdir(old_root_path, 0777); 

    umount2("/sys", MNT_DETACH);

    if (pivot_root(new_root, old_root_path) != 0) {
        perror("pivot_root");
        return -1;
    }
    log_debug("Pivoted root");

    if (chdir("/") != 0) {
        perror("chdir /");
        return -1;
    }

    if (umount2("/old_root", MNT_DETACH) != 0) {
        perror("umount old_root");
    }
    rmdir("/old_root");

    // 6. Mount PV filesystems
    mkdir("/proc", 0755);
    mkdir("/sys", 0755);
    mkdir("/dev", 0755);

    if (mount("proc", "/proc", "proc", 0, NULL) != 0) {
        perror("mount proc");
        return -1;
    }
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) != 0) {
        perror("mount sysfs (inner)");
    }
    
    // 7. POPULATE /dev
    if (mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755") != 0) {
        perror("mount dev tmpfs");
    } else {
        mknod("/dev/null", S_IFCHR | 0666, makedev(1, 3));
        mknod("/dev/zero", S_IFCHR | 0666, makedev(1, 5));
        mknod("/dev/full", S_IFCHR | 0666, makedev(1, 7));
        mknod("/dev/random", S_IFCHR | 0666, makedev(1, 8));
        mknod("/dev/urandom", S_IFCHR | 0666, makedev(1, 9));
        mknod("/dev/tty", S_IFCHR | 0666, makedev(5, 0));
        mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));
        mknod("/dev/ptmx", S_IFCHR | 0666, makedev(5, 2));
    }
    log_debug("Dev nodes populated");

    // 8. Exec Command
    setenv("PATH", "/bin:/usr/bin:/sbin:/usr/sbin", 1);
    
    printf("[Container] Executing: %s\n", config->argv[0]);
    fflush(stdout);

    // Verify file exists
    struct stat st;
    if (stat(config->argv[0], &st) != 0) {
         fprintf(stderr, "[Container] Error: Executable %s not found!\n", config->argv[0]);
    }

    if (execvp(config->argv[0], config->argv) != 0) {
        perror("execvp");
        return -1;
    }

    return 0;
}
