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
#include "container.h"

// Declaration for pivot_root syscall wrapper
static int pivot_root(const char *new_root, const char *put_old) {
    return syscall(SYS_pivot_root, new_root, put_old);
}

int container_start(void *arg) {
    struct child_config *config = (struct child_config *)arg;

    printf("[Container] Inside child process (PID: %d)\n", getpid());
    fflush(stdout);

    // 1. Setup Filesystem Isolation (Promote to private immediately)
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
        perror("mount / private");
        return -1;
    }

    // 2. Mount sysfs to see correct network devices
    // We assume /sys exists on host and we can mount over it temporarily
    // IMPORTANT: We must unmount the existing /sys first to ensure we aren't just binding the host's one
    umount2("/sys", MNT_DETACH); 
    
    // This is required for /sys/class/net scanning to work in the new network namespace
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) != 0) {
        perror("mount sysfs");
        // Proceeding might fail network config, but let's try
    }

    // 3. Wait for Parent to setup Network
    char buf[2];
    if (read(config->pipe_fd, buf, 2) != 2) {
        perror("read pipe");
        return -1;
    }
    close(config->pipe_fd);

    // Configure Network (while we still have access to host tools)
    // We assume ip command exists on host
    printf("[Container] Configuring network...\n");
    system("ip link set lo up");
    
    // We moved vethc<PID> here. We don't know the exact name easily unless we pass it, but
    // since it's the only interface besides lo (usually), or we can try renaming all.
    // However, the parent named it vethc<PID>.
    // To make it generic "eth0", we need to find it.
    // Simpler hack: We know the PID.
    char cmd[256];
    
    // Renaming is tricky if we don't know the exact name or if 'ip' tool version behaves differently.
    // Let's rely on the fact that we can guess the name: vethc<PID>
    // But wait, getpid() inside the new PID namespace returns 1!
    // The name was created based on the PARENT's view of the child PID.
    // We don't know that PID inside here easily unless passed in config.
    // Actually, we can just look for the interface that isn't lo.
    // Or, better, pass the child PID (host view) in config?
    // No, Main.c knows the child_pid AFTER clone. But config is passed to clone.
    // So config cannot contain the child_pid easily without shared mem or pipe message.
    
    // Let's iterate interfaces? No, system("ip link set dev $(ls /sys/class/net | grep veth) name eth0")?
    // A bit hacky.
    // Alternative: Just bring up whatever is there.
    // Assume there is only one non-lo interface.
    // "ip link set $(ls /sys/class/net | grep -v lo | head -n 1) name eth0"
    
#include <dirent.h>

    // ... inside container_start ...
    
    // Find the network interface that is NOT "lo"
    // We scan /sys/class/net
    DIR *d;
    struct dirent *dir;
    char iface_name[256] = {0};
    
    d = opendir("/sys/class/net");
    if (d) {
        while ((dir = readdir(d)) != NULL) {
            if (strcmp(dir->d_name, ".") == 0 || strcmp(dir->d_name, "..") == 0) continue;
            if (strcmp(dir->d_name, "lo") == 0) continue;
            // Also ignore things that are not directories/links?
            // But sysfs structure is reliable usually.
            
            // Found it!
            strncpy(iface_name, dir->d_name, sizeof(iface_name) - 1);
            break;
        }
        closedir(d);
    }
    
    if (iface_name[0] == 0) {
        fprintf(stderr, "Error: No network interface found inside container!\n");
    } else {
        printf("[Container] Found interface: %s\n", iface_name);
        fflush(stdout); // Ensure we see this
        
        // Only rename if it's not already eth0
        if (strcmp(iface_name, "eth0") != 0) {
            char cmd[512];
            snprintf(cmd, sizeof(cmd), "ip link set %s name eth0", iface_name);
            if (system(cmd) != 0) {
                 perror("ip link set name");
                 sleep(1); // Give stderr a moment
            }
        }
        
        system("ip link set eth0 up");
    }
    
    // Assign IP.
    // Simple scheme: 10.0.0.x. We need a unique IP.
    // We don't have the "ID" as an integer easily, but we have the ID string "ctr-XXXX".
    // We can parse it.
    int ip_suffix = 2;
    if (strncmp(config->id, "ctr-", 4) == 0) {
        ip_suffix = atoi(config->id + 4) % 250 + 2; // Range 2-252
    }
    
    snprintf(cmd, sizeof(cmd), "ip addr add 10.0.0.%d/24 dev eth0", ip_suffix);
    system(cmd);
    system("ip route add default via 10.0.0.1");

    // 4. Setup Hostname
    if (sethostname(config->hostname, strlen(config->hostname)) != 0) {
        perror("sethostname");
        return -1;
    }

    // (Root is already private from step 1)

    // --- OverlayFS Logic ---
    // We assume the rootfs path passed in is the "base" (lowerdir).
    // We need to construct paths for upper, work, and merged.
    // For simplicity in this lab, we derive them from the parent of rootfs or assume fixed paths relative to CWD,
    // BUT since we are inside a clone, getting CWD might be tricky if we haven't changed it.
    // The cleanest way for this demo is to mount OverlayFS *before* we chdir/pivot.
    
    // Construct options string: lowerdir=...,upperdir=...,workdir=...
    // We'll hardcode relative paths assuming we run from 'minic' dir for the demo simplicity, 
    // or better, pass them in config. simpler: Assume rootfs is lower, and siblings are upper/work.
    
    char workdir[512];
    char upperdir[512];
    char mergeddir[512];
    
    // config->rootfs is like ".../images/alpine"
    // We want ".../images/upper", ".../images/work", ".../images/merged"
    // We'll do simple string manipulation.
    char base_dir[512];
    strcpy(base_dir, config->rootfs);
    char *last_slash = strrchr(base_dir, '/');
    if (last_slash) *last_slash = '\0'; // Strip 'alpine'
    
    snprintf(upperdir, sizeof(upperdir), "%s/upper", base_dir);
    snprintf(workdir, sizeof(workdir), "%s/work", base_dir);
    snprintf(mergeddir, sizeof(mergeddir), "%s/merged", base_dir);
    
    // Ensure merged dir exists (it should from setup script, but good to be safe)
    mkdir(mergeddir, 0777);

    char mount_opts[2048];
    snprintf(mount_opts, sizeof(mount_opts), "lowerdir=%s,upperdir=%s,workdir=%s", config->rootfs, upperdir, workdir);
    
    printf("[Container] Mounting OverlayFS...\n");
    if (mount("overlay", mergeddir, "overlay", 0, mount_opts) != 0) {
        perror("mount overlay");
        return -1;
    }
    
    // Now we pivot into the MERGED directory, not the RO base
    char *new_root = mergeddir;

    // Bind mount the new root to itself (pivot_root requirement)
    if (mount(new_root, new_root, NULL, MS_BIND | MS_REC, NULL) != 0) {
        perror("mount bind new_root");
        return -1;
    }

    // Create a directory for old_root within the new root
    char old_root_path[256];
    snprintf(old_root_path, sizeof(old_root_path), "%s/old_root", new_root);
    mkdir(old_root_path, 0777); // Ensure it exists

    // Unmount temporary sysfs before pivoting
    // We want the new root to be clean
    if (umount2("/sys", MNT_DETACH) != 0) {
        perror("umount sysfs temp");
    }

    // pivot_root
    if (pivot_root(new_root, old_root_path) != 0) {
        perror("pivot_root");
        return -1;
    }

    // Change directory to /
    if (chdir("/") != 0) {
        perror("chdir /");
        return -1;
    }

    // Unmount old_root and remove it (cleaner)
    if (umount2("/old_root", MNT_DETACH) != 0) {
        perror("umount old_root");
    }
    rmdir("/old_root");

    // 6. Mount Proc and Sysfs
    if (mount("proc", "/proc", "proc", 0, NULL) != 0) {
        perror("mount proc");
        return -1;
    }
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) != 0) {
        perror("mount sysfs (inner)");
    }

    // 4. Exec Command
    // Set PATH explicitly for Alpine
    setenv("PATH", "/bin:/usr/bin:/sbin:/usr/sbin", 1);
    
    printf("[Container] Executing: %s\n", config->argv[0]);
    fflush(stdout);

    if (execvp(config->argv[0], config->argv) != 0) {
        perror("execvp");
        fprintf(stderr, "Failed to exec: %s. Error: %s\n", config->argv[0], strerror(errno));
        
        // Debugging: Check if file exists
        struct stat st;
        if (stat(config->argv[0], &st) == 0) {
             fprintf(stderr, "File exists. Mode: %o\n", st.st_mode);
        } else {
             // Try searching since execvp should have done it, but let's manual check common paths
             fprintf(stderr, "File not found in PATH lookup.\n");
        }
        return -1;
    }

    return 0;
}
