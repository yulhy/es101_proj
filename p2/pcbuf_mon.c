#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>

int main(void) {
    int fd;
    int ret;
    char buf[2048];
    char *line;

    while (1) {
        fd = open("/dev/pcbuf", O_RDONLY);

        if (fd < 0) {
            perror("open");
            return 1;
        }

        ret = read(fd, buf, sizeof(buf) - 1);
        close(fd);

        if (ret < 0) {
            perror("read");
            return 1;
        }

        buf[ret] = '\0';
        line = strtok(buf, "\n");
        
        if (line != NULL) {
            printf("%s\n", line);
        }
        line = strtok(NULL, "\n");

        while (line != NULL) {
            printf("[SW] %s\n", line);
            line = strtok(NULL, "\n");
        }
        fflush(stdout);
        sleep(1);
    }
    return 0;
}