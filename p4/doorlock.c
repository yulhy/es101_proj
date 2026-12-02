// 문제 4번: 스위치 입력과 커널 타이머를 이용한 전자 도어록 드라이버
#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/timer.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/spinlock.h>
#include <linux/jiffies.h>

// 문자 디바이스 주 번호와 도어록 상태값 정의
#define DEV_MAJOR_NUMBER 234
#define DEV_NAME "doorlock"
#define LOCKED 0
#define OPEN 1
#define ERROR 2
#define BLOCKED 3
#define HIGH    1
#define LOW     0

// 인터럽트, 타이머, read/write에서 공유하는 상태와 비밀번호 보호
static DEFINE_SPINLOCK(doorlock_lock);
static int state = LOCKED;
// 초기 비밀번호와 현재 입력 배열
static int pin[4] = {1, 2, 0, 3};
static int input[4] = {0, 0, 0, 0};
// 입력된 숫자 개수 및 연속 오류 횟수
static int digits = 0;
static int errors = 0;

// 마지막 입력 시각과 타이머 만료 시각 (jiffies 단위)
static unsigned long last_input = 0;
static unsigned long expire_time = 0;                       //타이머 만료 시각 저장

// 상태 유지 시간 및 입력 시간 제한을 관리하는 타이머
static struct timer_list doorlock_timer;

// LED와 스위치의 GPIO 번호 및 스위치별 IRQ 번호
int led[4] = {23, 24, 25, 1};
int sw[4] = {4, 17, 27, 22};
int sw_irq[4];

// 현재 상태에 해당하는 LED만 켜고 나머지는 끄는 함수
static void set_leds(int curr_state) {
    int i;
    for (i = 0; i < 4; i++) {
        if (i == curr_state) {
            gpio_set_value(led[i], HIGH);
        }
        else {
            gpio_set_value(led[i], LOW);
        }
    }
}

// 저장된 비밀번호와 입력된 네 자리 숫자를 비교
static int check_pin(void) {
    int i;
    for (i = 0; i < 4; i++) {
        if (pin[i] != input[i]) {
            return 0;
        }
    }
    return 1;
}

// 입력 배열과 입력 개수 초기화
static void clear_input(void) {
    int i;

    for (i = 0; i < 4; i++) {
        input[i] = 0;
    }
    digits = 0;
}

// 상태 번호를 로그와 status 출력에 사용할 문자열로 변환
static const char *state_name(int curr_state) {
    switch(curr_state) {
        case OPEN :
            return "OPEN";
        
        case ERROR :
            return "ERROR";

        case BLOCKED :
            return "BLOCKED";

        case LOCKED : 
            return "LOCKED";
        default :
            return "UNKNOWN";
    }
}

// 스위치 인터럽트 처리: 숫자 입력, 비밀번호 비교 및 상태 변경
static irqreturn_t irq_handler(int irq, void *dev_id) {
    int digit;
    unsigned long flags;
    int curr_state;
    int curr_errors;
    int curr_digits;
    int timeout = 0;

    // request_irq에서 전달한 dev_id를 스위치 번호(0~3)로 변환
    digit = (int)(long)dev_id;

    spin_lock_irqsave(&doorlock_lock, flags);

    // LOCKED 상태가 아니면 입력을 무시하고 타이머는 그대로 유지
    if (state != LOCKED) {
        curr_state = state;
        spin_unlock_irqrestore(&doorlock_lock, flags);
        printk(KERN_INFO "[doorlock] digit=%d ignored (%s)\n" ,digit, state_name(curr_state));
        return IRQ_HANDLED;
    }

    // 이전 입력 후 5초 이상 지났으면 기존 입력부터 초기화
    if (digits > 0 && jiffies - last_input >= HZ * 5) {
        clear_input();
         timeout = 1;
    }

    // 입력된 숫자를 저장하고 마지막 입력 시각 갱신
    input[digits] = digit;
    digits++;
    last_input = jiffies;

    curr_digits = digits;

    // 네 번째 숫자가 입력되면 비밀번호 비교
    if (digits == 4) {
        if (check_pin() == 1) {
            // 비밀번호가 일치하면 오류 횟수를 초기화하고 잠금 해제
            errors = 0;
            state = OPEN;
            clear_input();

        }
        else {
            // 비밀번호가 틀리면 오류 횟수 증가, 세 번째 오류에서 입력 차단
            errors++;
            if (errors == 3) {
                state = BLOCKED;

            }
            else {
                state = ERROR;

            }
            clear_input();
        }
        
    }

    // 현재 상태에 따라 타이머의 다음 만료 시각 설정
    switch(state) {
        case OPEN : 
            expire_time = jiffies + HZ * 5;
            mod_timer(&doorlock_timer, expire_time);
            break;

        case ERROR : 
            expire_time = jiffies + HZ * 1;
            mod_timer(&doorlock_timer, expire_time);
            break;

        case BLOCKED : 
            expire_time = jiffies + HZ * 10;
            mod_timer(&doorlock_timer, expire_time);
            break;

        // 입력 도중에는 마지막 입력을 기준으로 5초 제한 적용
        case LOCKED : 
            expire_time = last_input + HZ * 5;
            mod_timer(&doorlock_timer, expire_time);
            break;
    }

    // 로그에 사용할 상태와 오류 횟수를 지역 변수에 복사한 뒤 락 해제
    curr_state = state;
    curr_errors = errors;
    spin_unlock_irqrestore(&doorlock_lock, flags);

    if (timeout == 1) {
        printk(KERN_INFO "[doorlock] input cleared (timeout)\n");
    }

    // 입력 숫자와 입력 개수를 커널 로그에 출력
    printk(KERN_INFO "[doorlock] digit=%d (digits=%d)\n", digit, curr_digits);

    switch(curr_state) {
        case OPEN : 
            printk(KERN_INFO "[doorlock] state LOCKED -> OPEN (MATCH)\n");
            break;

        case ERROR :
            printk(KERN_INFO "[doorlock] state LOCKED -> ERROR (WRONG errors=%d)\n", curr_errors);
            break;

        case BLOCKED :
            printk(KERN_INFO "[doorlock] state LOCKED -> BLOCKED (BLOCK)\n");
            break;
        }
    // 상태가 변경된 경우 해당 상태의 LED 출력
    if (curr_state != LOCKED) {
        set_leds(curr_state);
    }

    return IRQ_HANDLED;
}
// 타이머 콜백: 상태 유지 시간이 끝나면 잠금 상태로 복귀
static void doorlock_timer_cb(struct timer_list *timer) {
    int curr_state;
    int prev_state;
    unsigned long flags;
    int timeout = 0;

    spin_lock_irqsave(&doorlock_lock, flags);
    if (time_before(jiffies, expire_time)) {                                          //현재 시각이 타이머 만료 시간보다 이전이면 락 헤제
        spin_unlock_irqrestore(&doorlock_lock, flags);
        return;
    }
    prev_state = state;

    // OPEN과 ERROR는 잠금 상태로 복귀하고 BLOCKED 종료 시 오류 횟수도 초기화
    switch(state) {
        case OPEN :
            state = LOCKED;
            break;

        case ERROR :
            state = LOCKED;
            break;

        case BLOCKED :
            state = LOCKED;
            errors = 0;
            clear_input();
            break;

        // LOCKED 상태에서 입력 제한 시간을 넘겼으면 입력만 초기화
        case LOCKED :
            if(digits > 0 && jiffies - last_input >= HZ * 5) {
                clear_input();
                timeout = 1;
            }
            break;
    }

    // 변경된 상태를 복사하고 락 해제
    curr_state = state;
    spin_unlock_irqrestore(&doorlock_lock, flags);

    // 상태 변경 로그 출력 및 LED 갱신
    if (prev_state != curr_state) {
        printk(KERN_INFO "[doorlock] state %s -> %s (TIMEOUT)\n", state_name(prev_state), state_name(curr_state));

        set_leds(curr_state);
    }

    if (timeout == 1) {
        printk(KERN_INFO "[doorlock] input cleared (timeout)\n");
    }
}

// 사용자 프로그램에 현재 도어록 상태를 전달하는 read 함수
static ssize_t doorlock_read(struct file *file, char *buf, size_t length, loff_t *ofs) {
    int curr_state;
    int curr_digits;
    int curr_errors;
    int remain = 0;
    int len;
    unsigned long flags;
    unsigned long now;
    char read_buf[128];

    // 공유 상태를 락으로 보호하면서 지역 변수에 복사
    spin_lock_irqsave(&doorlock_lock, flags);
    curr_state = state;
    curr_digits = digits;
    curr_errors = errors;
    now = jiffies;

    // OPEN과 BLOCKED 상태에서 남은 시간을 초 단위로 계산
    if (state == OPEN || state == BLOCKED) {
        if (time_before(now, expire_time)) {
            remain = (expire_time - now) / HZ;
        }
    }
    spin_unlock_irqrestore(&doorlock_lock, flags);

    // 상태, 입력 개수, 오류 횟수, 남은 시간을 한 줄로 구성
    len = sprintf(read_buf, "state=%s digits=%d errors=%d remain=%d\n",state_name(curr_state), curr_digits, curr_errors, remain);

    // 파일 오프셋 검사: 잘못된 위치는 오류, 끝까지 읽으면 EOF 반환
    if (*ofs < 0) {
        return -EINVAL;
    }

    if (*ofs >= len) {
        return 0;
    }

    // 사용자가 요청한 길이를 실제 남은 데이터 길이에 맞춤
    if (length > len - *ofs) {
        length = len - *ofs;
    }

    // 커널 버퍼의 상태 문자열을 사용자 공간으로 복사
    if (copy_to_user(buf, read_buf + *ofs, length)) {
        return -EFAULT;
    }

    // 읽은 바이트 수만큼 파일 위치 이동
    *ofs += length;
    return length;
}

// 사용자 명령을 검사하고 조건에 맞으면 비밀번호를 변경하는 write 함수
static ssize_t doorlock_write(struct file *file,const char *buf, size_t length, loff_t *ofs) {
    char write_buf[32];
    char command[8] = "setpin ";
    int new_pin[4];
    int i;
    unsigned long flags;

    // 입력 길이가 버퍼 크기를 넘지 않도록 검사
    if (length >= sizeof(write_buf)) {
        printk(KERN_INFO "[doorlock] setpin rejected\n");
        return -EINVAL;
    }

    // 사용자 공간의 명령을 커널 버퍼로 복사
    if (copy_from_user(write_buf, buf, length)) {
        return -EFAULT;
    }
    
    write_buf[length] = '\0';

    // setpin 뒤에 네 자리 숫자가 오는 길이인지 확인
    if (length != 11) {
        printk(KERN_INFO "[doorlock] setpin rejected\n");
        return -EINVAL;
    }

    // 명령어 앞부분이 setpin과 공백인지 비교
    for (i = 0; i < 7; i++) {
        if (command[i] != write_buf[i]) {
            printk(KERN_INFO "[doorlock] setpin rejected\n");
            return -EINVAL;
        }
    }

    // 각 숫자가 0~3인지 검사하고 정수로 변환
    for (i = 0; i < 4; i++) {
        if (write_buf[i + 7] < '0' || write_buf[i + 7] > '3') {
            printk(KERN_INFO "[doorlock] setpin rejected\n");
            return -EINVAL;
        }
        new_pin[i] = write_buf[i + 7] - '0';
    }

    // 잠김 상태이고 입력 및 오류 횟수가 모두 0일 때만 변경 허용
    spin_lock_irqsave(&doorlock_lock, flags);
    if (state != LOCKED || digits != 0 || errors != 0) {
        spin_unlock_irqrestore(&doorlock_lock, flags);
        printk(KERN_INFO "[doorlock] setpin rejected\n");
        return -EINVAL;
    }

    // 새 비밀번호를 저장하고 락 해제
    for (i = 0; i < 4; i++) {
        pin[i] = new_pin[i];
    }
     spin_unlock_irqrestore(&doorlock_lock, flags);
     printk(KERN_INFO "[doorlock] pin changed\n");
    
     
     return length;
}

// 문자 디바이스의 read/write 함수 연결
static struct file_operations doorlock_fops = {
    .owner = THIS_MODULE,
    .read = doorlock_read,
    .write = doorlock_write,
};

// 모듈 적재 시 필요한 하드웨어와 타이머 초기화
static int __init doorlock_init(void) {
    int i;
    int ret;
    // 초기화 실패 시 이미 확보한 자원만 해제하기 위한 개수
    int led_count = 0;
    int sw_count = 0;
    int irq_count = 0;
    int led_output_count = 0;

    // 도어록 타이머와 콜백 함수 연결
    timer_setup(&doorlock_timer, doorlock_timer_cb, 0);

    // LED GPIO 확보 및 초기 LOCKED 상태에 맞춰 LED0만 점등
    for (i = 0; i < 4; i++) {
        ret = gpio_request(led[i], "LED");

        if (ret < 0) {
            printk(KERN_INFO "[doorlock] LED gpio_request failed\n");
            goto fail;
        }
        led_count++;

    if (i == 0) {
        ret = gpio_direction_output(led[i], HIGH);
    }
    else {
        ret = gpio_direction_output(led[i], LOW);
    }

    if (ret < 0) {
        printk(KERN_INFO "[doorlock] LED gpio_direction_output failed\n");
        goto fail;
    }
    led_output_count++;
}
    // 스위치 GPIO 확보 및 입력 방향 설정
    for (i = 0; i < 4; i++) {
        ret = gpio_request(sw[i], "SW");

        if (ret < 0) {
            printk(KERN_INFO "[doorlock] SW gpio_request failed\n");
            goto fail;
        }
        sw_count++;

        ret = gpio_direction_input(sw[i]);

        if (ret < 0) {
            printk(KERN_INFO "[doorlock] SW gpio_direction_input failed\n");
            goto fail;
        }

    }

    // 스위치 GPIO를 IRQ 번호로 변환
    for (i = 0; i < 4; i++) {
        sw_irq[i] = gpio_to_irq(sw[i]);
        if (sw_irq[i] < 0) {
            printk(KERN_INFO "[doorlock] gpio_to_irq failed\n");
            ret = sw_irq[i];
            goto fail;
        }
    }

    // 상승 에지 인터럽트 등록, dev_id에 스위치 번호 전달
    for (i = 0; i < 4; i++) {
        ret = request_irq(sw_irq[i], irq_handler, IRQF_TRIGGER_RISING, DEV_NAME, (void *)(long)i);
        if (ret < 0) {
            printk(KERN_INFO "[doorlock] request_irq failed\n");
            goto fail;
        }
        irq_count++;
    }

    // 문자 디바이스 등록
    ret = register_chrdev(DEV_MAJOR_NUMBER, DEV_NAME, &doorlock_fops);

    if (ret < 0) {
        printk(KERN_INFO "[doorlock] register_chrdev failed\n");
        goto fail;
    }
    printk(KERN_INFO "[doorlock] loaded (pin=1203)\n");

    return 0;

// 초기화 실패 시 확보한 IRQ, 타이머, GPIO 정리
fail:
    for (i = 0; i < irq_count; i++) {
        free_irq(sw_irq[i], (void *)(long)i);
    }
    del_timer_sync(&doorlock_timer);

    for (i = 0; i < sw_count; i++) {
        gpio_free(sw[i]);
    }

    for (i = 0; i < led_output_count; i++) {
        gpio_set_value(led[i], LOW);
    }
    for (i = 0; i < led_count; i++) {
        gpio_free(led[i]);
    }
    return ret;
}

// 모듈 제거 시 사용한 자원 해제
static void __exit doorlock_exit(void) {
    int i;

    // 문자 디바이스 등록 해제 후 인터럽트와 타이머 정리
    unregister_chrdev(DEV_MAJOR_NUMBER, DEV_NAME);

    for (i=0; i<4; i++) {
        free_irq(sw_irq[i], (void *)(long)i);
    }
    
    // 실행 중인 타이머 콜백이 끝날 때까지 기다리고 타이머 제거
    del_timer_sync(&doorlock_timer);

    // 모든 LED를 끈 뒤 GPIO 반환
    for (i = 0; i < 4; i++) {
        gpio_set_value(led[i], LOW);
    }

    for (i = 0; i < 4; i++) {
        gpio_free(sw[i]);
    }

    for (i = 0; i < 4; i++) {
        gpio_free(led[i]);
    }
    printk(KERN_INFO "[doorlock] unloaded\n");
}

// 모듈 적재 및 제거 함수 등록
module_init(doorlock_init);
module_exit(doorlock_exit);

MODULE_LICENSE("GPL");