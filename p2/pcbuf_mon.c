// 문제 2번: 생산자-소비자 상태와 스위치 이벤트를 출력하는 사용자 프로그램
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>

// 장치 파일에서 상태와 이벤트를 반복해서 읽음
int main(void) {
    int fd;
    int ret;
    char buf[2048];
    char *line;

    while (1) {
        // 매번 장치 파일을 읽기 전용으로 열어 파일 오프셋을 초기화
        fd = open("/dev/pcbuf", O_RDONLY);

        // 장치 파일 열기 실패 시 오류 출력 후 종료
        if (fd < 0) {
            perror("open");
            return 1;
        }

        // 문자열 종료 문자 공간을 남겨 데이터를 읽고 장치 파일 닫기
        ret = read(fd, buf, sizeof(buf) - 1);
        close(fd);

        // read 실패 시 오류 출력 후 종료
        if (ret < 0) {
            perror("read");
            return 1;
        }

        // 문자열 종료 문자를 추가하고 줄바꿈을 기준으로 분리
        buf[ret] = '\0';
        line = strtok(buf, "\n");
        
        // 첫 번째 줄은 버퍼 상태이므로 그대로 출력
        if (line != NULL) {
            printf("%s\n", line);
        }
        // 두 번째 줄부터는 스위치 이벤트
        line = strtok(NULL, "\n");

        // 각 이벤트 앞에 [SW]를 붙여 출력
        while (line != NULL) {
            printf("[SW] %s\n", line);
            line = strtok(NULL, "\n");
        }
        // 출력 버퍼를 비우고 1초 후 다시 상태 조회
        fflush(stdout);
        sleep(1);
    }
    return 0;
}