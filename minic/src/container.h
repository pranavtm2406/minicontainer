#ifndef CONTAINER_H
#define CONTAINER_H

struct child_config {
    int argc;
    char **argv;
    char *rootfs;
    char *hostname;
    char *mem_limit;
    char *pid_limit;
    char *id;
    int pipe_fd;
};

int container_start(void *arg);

#endif
