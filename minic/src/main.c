#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <sys/wait.h>
#include <unistd.h>
#include <getopt.h>
#include "container.h"
#include "cgroups.h"
#include <time.h>

#define STACK_SIZE (1024 * 1024)

// Structure to pass arguments to the child process


int main(int argc, char *argv[]) {
    struct child_config config = {0};
    int option = 0;
    char *stack = 0;

    // Default values
    // Generate semi-random container ID
    char container_id[16];
    srand(time(NULL));
    snprintf(container_id, sizeof(container_id), "ctr-%d", rand() % 10000);
    config.id = container_id;

    // Parse arguments
    struct option long_options[] = {
        {"rootfs", required_argument, 0, 'r'},
        {"cmd", required_argument, 0, 'c'},
        {"mem-limit", required_argument, 0, 'm'},
        {"pid-limit", required_argument, 0, 'p'},
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0}
    };

    char *cmd_string = NULL;

    while ((option = getopt_long(argc, argv, "r:c:m:p:h", long_options, NULL)) != -1) {
        switch (option) {
            case 'r': config.rootfs = optarg; break;
            case 'c': cmd_string = optarg; break;
            case 'm': config.mem_limit = optarg; break;
            case 'p': config.pid_limit = optarg; break;
            case 'h':
                printf("Usage: %s --rootfs <path> --cmd <command> [--mem-limit <limit>] [--pid-limit <limit>]\n", argv[0]);
                return 0;
            default: exit(EXIT_FAILURE);
        }
    }

    if (!config.rootfs || !cmd_string) {
        fprintf(stderr, "Error: --rootfs and --cmd are required.\n");
        return EXIT_FAILURE;
    }

    // Parse command string into argv
    char *new_argv[] = { "/bin/sh", "-c", cmd_string, NULL };
    config.argv = new_argv;

    printf("Starting minic container: %s\n", container_id);
    printf("RootFS: %s\n", config.rootfs);
    printf("Command: %s\n", cmd_string);
    fflush(stdout);

    // Setup cgroups
    if (setup_cgroups(container_id, config.mem_limit, config.pid_limit) != 0) {
        fprintf(stderr, "Failed to setup cgroups\n");
        return EXIT_FAILURE;
    }

    // Setup pipe for synchronization
    int pipefd[2];
    if (pipe(pipefd) == -1) {
        perror("pipe");
        cleanup_cgroups(container_id);
        return EXIT_FAILURE;
    }
    config.pipe_fd = pipefd[0]; // Read end for child

    // Allocate stack for child process
    stack = malloc(STACK_SIZE);
    if (!stack) {
        perror("malloc stack");
        cleanup_cgroups(container_id);
        return EXIT_FAILURE;
    }

    // Clone process
    int flags = CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWUTS | CLONE_NEWNET | CLONE_NEWIPC | SIGCHLD;
    
    pid_t child_pid = clone(container_start, stack + STACK_SIZE, flags, &config);
    if (child_pid == -1) {
        perror("clone");
        free(stack);
        cleanup_cgroups(container_id);
        return EXIT_FAILURE;
    }

    // Add child PID to cgroup
    if (add_to_cgroup(container_id, child_pid) != 0) {
        fprintf(stderr, "Failed to add child to cgroup\n");
        kill(child_pid, SIGKILL);
        waitpid(child_pid, NULL, 0);
        free(stack);
        cleanup_cgroups(container_id);
        return EXIT_FAILURE;
    }

    // Network Setup (Parent Side)
    // 1. Create bridge if not exists (flaky, better assume partial pre-exist, but we'll try)
    system("ip link add name minic0 type bridge 2>/dev/null");
    system("ip addr add 10.0.0.1/24 dev minic0 2>/dev/null");
    system("ip link set minic0 up");
    // Enable NAT (masquerade) - simple rule
    system("iptables -t nat -A POSTROUTING -s 10.0.0.0/24 ! -d 10.0.0.0/24 -j MASQUERADE 2>/dev/null");

    // 2. Create veth pair
    char veth_host[32], veth_guest[32];
    snprintf(veth_host, sizeof(veth_host), "veth%d", child_pid);
    snprintf(veth_guest, sizeof(veth_guest), "vethc%d", child_pid);

    char cmd[512];
    // Create pair
    snprintf(cmd, sizeof(cmd), "ip link add %s type veth peer name %s", veth_host, veth_guest);
    system(cmd);

    // Attach host side to bridge
    snprintf(cmd, sizeof(cmd), "ip link set %s master minic0", veth_host);
    system(cmd);
    snprintf(cmd, sizeof(cmd), "ip link set %s up", veth_host);
    system(cmd);

    // Move guest side to child namespace
    snprintf(cmd, sizeof(cmd), "ip link set %s netns %d", veth_guest, child_pid);
    system(cmd);

    // Signal child to proceed
    close(pipefd[0]); // Close read end
    if (write(pipefd[1], "OK", 2) != 2) {
        perror("write pipe");
    }
    close(pipefd[1]);

    printf("Container started with PID: %d\n", child_pid);
    printf("Network configured. Waiting for termination...\n");

    waitpid(child_pid, NULL, 0);
    printf("Container terminated.\n");

    // Cleanup Network (host side veth is auto-deleted when child dies/ns destroys, but good practice)
    // cleanup_cgroups(container_id);
    cleanup_cgroups(container_id);
    free(stack);

    return EXIT_SUCCESS;
}
