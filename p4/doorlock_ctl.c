// 문제 4번: 도어록 상태 조회 및 비밀번호 변경 사용자 프로그램
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

// 명령을 반복 입력받아 문자 디바이스에 전달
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

        // 표준 입력에서 한 줄을 읽고 입력 종료 시 반복문 종료
        if (fgets(command, sizeof(command), stdin) == NULL) {
            break;
        }
        // 줄바꿈을 제외한 명령 길이 계산
        length = 0;

        while (command[length] != '\0' && command[length] != '\n') {
            length++;
        }
        // 줄바꿈 위치에 문자열 종료 문자 저장
        command[length] = '\0';

        // q 명령이면 프로그램 종료
        if (length == 1 && command[0] == 'q') {
            break;
        }

        // 입력된 명령이 status인지 길이와 문자 비교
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
        // status 명령이면 장치 파일을 읽기 전용으로 열기
        if (check == 1) {
            file = open("/dev/doorlock", O_RDONLY);

            if (file < 0) {
                printf("driver open failed!\n");
                continue;
            }
            // 드라이버에서 현재 상태 문자열 읽기
            ret = read(file, buf, sizeof(buf) - 1);

            if (ret < 0) {
                printf("read failed!\n");
            }
            else {
                // 읽은 문자열 끝에 종료 문자를 붙인 뒤 화면에 출력
                buf[ret] = '\0';
                printf("%s", buf);
            }
            // 장치 파일을 닫고 다음 명령 입력
            close(file);
            continue;
            }
            // status가 아닌 경우 setpin 명령인지 앞의 여섯 문자 비교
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

            // setpin 명령이면 장치 파일을 쓰기 전용으로 열기
            if (check == 1) {
                file = open("/dev/doorlock", O_WRONLY);

                if (file < 0) {
                    printf("driver open failed!\n");
                    continue;
                }
                // 명령 전체를 드라이버에 전달하여 비밀번호 변경 요청
                ret = write(file, command, length);

                // 드라이버의 반환값에 따라 실패 원인 또는 성공 메시지 출력
                if (ret < 0) {
                    perror("setpin failed");
                }
                else {
                    printf("ok\n");
                }
                // 명령 처리가 끝난 장치 파일 닫기
                close(file);
            }
            // 지원하지 않는 명령 처리
            else {
                printf("Invalid command\n");
            }
        }
        return 0;

}