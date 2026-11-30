#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

int main(void) {
    int file;
    int ret;
    int i;
    int length;
    int check;
    char command[128];
    char buf[128];
    char status[7] = "status";
    char setpin[7] = "setpin";

    while(1) {
        printf("> ");

        if (fgets(command, sizeof(command), stdin) == NULL) {
            break;
        }
        length = 0;

        while (command[length] != '\0' && command[length] != '\n') {
            length++;
        }
        command[length] = '\0';

        if (length == 1 && command[0] == 'q') {
            break;
        }

        check = 1;

        if (length != 6) {
            check = 0;
        }
        else {
            for (i = 0; i < 6; i++) {
                if (command[i] != status[i]) {
                    check = 0;
                }
            }
        }
        if (check == 1) {
            file = open("/dev/doorlock", O_RDONLY);

            if (file < 0) {
                printf("driver open failed!\n");
                continue;
            }
            ret = read(file, buf, sizeof(buf) - 1);

            if (ret < 0) {
                printf("read failed!\n");
            }
            else {
                buf[ret] = '\0';
                printf("%s", buf);
            }
            close(file);
            continue;
            }
            check = 1;

            if (length < 6) {
                check = 0;
            }
            else {
                for (i = 0; i < 6; i++) {
                    if (command[i] != setpin[i]) {
                        check = 0;
                    }
                }
            }

            if (check == 1) {
                file = open("/dev/doorlock", O_WRONLY);

                if (file < 0) {
                    printf("driver open failed!\n");
                    continue;
                }
                ret = write(file, command, length);

                if (ret < 0) {
                    perror("setpin failed");
                }
                else {
                    printf("ok\n");
                }
                close(file);
            }
            else {
                printf("Invalid command\n");
            }
        }
        return 0;

}