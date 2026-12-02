// 문제 2번: kfifo와 커널 스레드를 이용한 생산자-소비자 드라이버
#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kfifo.h>
#include <linux/spinlock.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>

// 생산자와 소비자의 설정 주기(ms), 데이터 버퍼 및 이벤트 최대 개수
#define PRODUCER_PERIOD 1000
#define CONSUMER_PERIOD 2000
#define BUFFER_SIZE 4
#define HIGH 1
#define LOW  0
#define EVENT_SIZE 20
// 문자 디바이스 등록에 사용할 주 번호와 이름
#define DEV_MAJOR_NUMBER 235
#define DEV_NAME "pcbuf"

// 버퍼가 가득 찬 생산자와 비어 있는 소비자를 위한 대기 큐
static DECLARE_WAIT_QUEUE_HEAD(not_full);
static DECLARE_WAIT_QUEUE_HEAD(not_empty);
// FIFO, 통계, 일시정지 플래그 등 공유 자원 보호
static DEFINE_SPINLOCK(pcbuf_lock);

// 생산자 및 소비자 커널 스레드의 포인터
struct task_struct *producer_thread = NULL;
struct task_struct *consumer_thread = NULL;
// 스위치 이벤트 한 건을 저장하는 구조체
struct pcbuf_event {
    char message[64];
};

DECLARE_KFIFO_PTR(event_fifo, struct pcbuf_event);                  //정수형 데이터를 저장 할 FIFO 선언, 이벤트 문자열이 담긴 구조체를 저장할 FIFO 선언
DECLARE_KFIFO_PTR(fifo, int);                                       //정수형 데이터를 저장할 typed kfifo 할당 선언
    // 다음 생산 번호, 생산/소비 횟수, 대기 횟수 및 일시정지 상태
    int i = 1;
    int produced = 0;
    int consumed = 0;
    int pwait = 0;
    int cwait = 0;
    int producer_pause = 0;
    int consumer_pause = 0;
    // 스위치와 LED에 연결된 GPIO 번호
    int sw[4] = {4, 17, 27, 22};
    int led[4] = {23, 24, 25, 1};
    // 스레드 종료 요청을 알리는 플래그
    int stopping = 0;
static void pcbuf_led_control(void);

static int kfifo_pcbuf_def(void) {                                  //버퍼 할당
    int ret;
    ret = kfifo_alloc(&fifo, BUFFER_SIZE, GFP_KERNEL);
    if (ret) {
        printk(KERN_ERR "error kfifo_alloc\n");
    }
    return ret;
}

// 스위치 이벤트를 저장할 FIFO 메모리 할당
static int pcbuf_event_init(void) {
    int ret;
    ret = kfifo_alloc(&event_fifo, EVENT_SIZE, GFP_KERNEL);
    if (ret < 0) {
        printk(KERN_ERR "error kfifo_alloc\n");
    }
    return ret;
}

// 이벤트 FIFO 메모리 반환
static void pcbuf_event_free(void) {
    kfifo_free(&event_fifo);
}

// 스위치 동작 결과를 이벤트 FIFO에 저장
static void pcbuf_event_add(const char *message) {
    struct pcbuf_event event;
    unsigned long flags;
    snprintf(event.message, sizeof(event.message), "%s", message);
    // 이벤트 FIFO 접근을 보호하고 논리적 최대 20개까지만 저장
    spin_lock_irqsave(&pcbuf_lock, flags);
    if (kfifo_len(&event_fifo) < EVENT_SIZE) {
        kfifo_in(&event_fifo, &event, 1);
    }
    spin_unlock_irqrestore(&pcbuf_lock, flags);
}

// 현재 버퍼 상태와 저장된 스위치 이벤트를 사용자 공간에 전달
static ssize_t pcbuf_read(struct file *file, char __user *buf, size_t length, loff_t *offset) {
    char *message;
    struct pcbuf_event *events;
    unsigned long flags;
    unsigned int sub_fifo, event_count;
    int sub_produced, sub_consumed;
    int sub_pwait, sub_cwait;
    int sub_producer_pause, sub_consumer_pause;
    int count = 0;
    int j;

    // 한 번 읽은 파일에서는 EOF를 반환하여 cat의 반복 출력 방지
    if (*offset > 0) {
        return 0;
    }

    // 커널 스택 사용량을 줄이기 위해 출력 버퍼를 동적 할당
    message = kmalloc(2048, GFP_KERNEL);
    if (message == NULL) {
        return -ENOMEM;
    }

    // 이벤트 배열도 동적 할당하고 실패하면 기존 메모리 반환
    events = kmalloc(sizeof(struct pcbuf_event) * EVENT_SIZE, GFP_KERNEL);

    if (events == NULL) {
        kfree(message);
        return -ENOMEM;
    }

    // 공유 통계와 FIFO 내용을 락으로 보호하며 지역 변수에 저장
    spin_lock_irqsave(&pcbuf_lock, flags);
    sub_fifo = kfifo_len(&fifo);
    sub_produced = produced;
    sub_consumed = consumed;
    sub_pwait = pwait;
    sub_cwait = cwait;
    sub_producer_pause = producer_pause;
    sub_consumer_pause = consumer_pause;

    // 이벤트 FIFO에서 최대 EVENT_SIZE개의 이벤트를 꺼냄
    event_count = kfifo_out(&event_fifo, events, EVENT_SIZE);
    spin_unlock_irqrestore(&pcbuf_lock, flags);

    // 첫 줄에 현재 상태와 생산/소비 및 대기 횟수 출력 형식 구성
    count = scnprintf(message, 2048, "level=%u produced=%d consumed=%d producer=%s consumer=%s pwait=%d cwait=%d\n",sub_fifo, sub_produced, sub_consumed, sub_producer_pause ? "paused" : "run", sub_consumer_pause ? "paused" : "run", sub_pwait, sub_cwait);

    // 이후 줄에 스위치 이벤트를 남은 버퍼 크기 내에서 추가
    for (j = 0; j < event_count; j++) {
        count += scnprintf(message + count, 2048 - count, "%s\n", events[j].message);
    }
    // 사용자 버퍼가 작으면 메모리를 해제하고 오류 반환
    if (length < count) {
        kfree(events);
        kfree(message);
        return -EINVAL;
    }

    // 사용자 공간으로 복사하고 실패 시 메모리 정리
    if (copy_to_user(buf, message, count)) {
        kfree(events);
        kfree(message);
        return -EFAULT;
    }

    // 파일 오프셋 갱신 및 임시 버퍼 해제
    *offset += count;

    kfree(events);
    kfree(message);
    
    return count;
}

// 문자 디바이스에 read 함수 연결
static struct file_operations pcbuf_fops = {
    .owner = THIS_MODULE,
    .read = pcbuf_read,
};

// 문자 디바이스 등록 및 실패 확인
static int pcbuf_device_init(void) {
    int ret;
    ret = register_chrdev(DEV_MAJOR_NUMBER, DEV_NAME, &pcbuf_fops);
    if(ret < 0) {
        printk(KERN_ERR "pcbuf register_chrdev failed!\n");
        return ret;
    }
    return 0;
}

// 문자 디바이스 등록 해제
static void pcbuf_device_free(void) {
    unregister_chrdev(DEV_MAJOR_NUMBER, DEV_NAME);
}

static int kfifo_pcbuf_init(int manual, int *number, unsigned int *result_fifo) {                                 //데이터 삽입
    int ret = 0;
    unsigned long flags;
    unsigned int sub_fifo;                                          //kfifo_len()은 unsigned int를 반환
    int sub_i;
    // 버퍼가 가득 차지 않았고 자동 생산이 허용되거나 수동 입력이면 삽입
    spin_lock_irqsave(&pcbuf_lock, flags);
    if (!kfifo_is_full(&fifo) && (manual == 1 || producer_pause == 0)) {
        ret = kfifo_in(&fifo, &i, 1);
        // 삽입 성공 시 다음 생산 번호와 생산 횟수 갱신
        if (ret == 1) {
            sub_fifo = kfifo_len(&fifo);
            sub_i = i;
            ++i;
            ++produced;
            // 수동 입력의 결과를 호출자에게 전달
            if (number != NULL) {
                *number = sub_i;
            }
            if (result_fifo != NULL) {
                *result_fifo = sub_fifo;
            }
        }
    }
    // 락 해제 후 LED 갱신, 대기 중인 소비자 깨우기 및 로그 출력
    spin_unlock_irqrestore(&pcbuf_lock, flags);
    if (ret==1) {
        pcbuf_led_control();
        wake_up_interruptible(&not_empty);
        printk(KERN_INFO "[pcbuf] put #%d (level=%u) by %s\n", sub_i, sub_fifo, manual ? "SW0" : "producer");
    }

    return ret;
}

static int kfifo_pcbuf_out(int manual, int *number, unsigned int *result_fifo) {                                  //데이터 추출
    int ret = 0;
    int val;
    unsigned int sub_fifo;                                         
    unsigned long flags;
    // 버퍼가 비어 있지 않고 자동 소비가 허용되거나 수동 입력이면 추출
    spin_lock_irqsave(&pcbuf_lock, flags);
    if (!kfifo_is_empty(&fifo) && (manual == 1 || consumer_pause == 0)) {
        ret = kfifo_out(&fifo, &val, 1);
        // 추출 성공 시 소비 횟수 및 결과 값 갱신
        if (ret == 1) {
            sub_fifo = kfifo_len(&fifo);                            
            ++consumed;
            if (number != NULL) {
                *number = val;
            }
            if (result_fifo != NULL) {
                *result_fifo = sub_fifo;
            }
        }
    }
    // 락 해제 후 LED 갱신, 대기 중인 생산자 깨우기 및 로그 출력
    spin_unlock_irqrestore(&pcbuf_lock, flags);
    if (ret == 1) {
        pcbuf_led_control();
        wake_up_interruptible(&not_full);    
        printk(KERN_INFO "[pcbuf] get #%d (level=%u) by %s\n", val, sub_fifo, manual ? "SW1" : "consumer");
    }
    return ret;
}

static void kfifo_pcbuf_free(void) {                                //버퍼 메모리 해제
    printk(KERN_INFO "kfifo_pcbuf_free!\n");
    kfifo_free(&fifo);
}

// 생산자가 데이터를 넣을 수 있는지 검사하는 대기 조건 함수
static int pcbuf_producer_ready(void) {
    int ret = 0;
    unsigned long flags;

    spin_lock_irqsave(&pcbuf_lock, flags);
    if (!kfifo_is_full(&fifo) && producer_pause == 0) {
        ret = 1;
    }
    spin_unlock_irqrestore(&pcbuf_lock, flags);

    return ret;
}

// 소비자가 데이터를 꺼낼 수 있는지 검사하는 대기 조건 함수
static int pcbuf_consumer_ready(void) {
    int ret = 0;
    unsigned long flags;

    spin_lock_irqsave(&pcbuf_lock, flags);
    if (!kfifo_is_empty(&fifo) && consumer_pause == 0) {
        ret = 1;
    }
    spin_unlock_irqrestore(&pcbuf_lock, flags);
    
    return ret;
}

// SW2 입력 시 생산자 일시정지 상태를 반전
static int pcbuf_producer_toggle(void) {
    unsigned long flags;
    int sub_producer_pause;

    spin_lock_irqsave(&pcbuf_lock, flags);
    if (producer_pause == 0) {
        producer_pause = 1;
    }
    else {
        producer_pause = 0;
    }
    // 변경된 상태를 복사한 뒤 생산자 대기 큐를 깨워 조건 재검사
    sub_producer_pause = producer_pause;
    spin_unlock_irqrestore(&pcbuf_lock, flags);
    wake_up_interruptible(&not_full);
    if (sub_producer_pause == 1) {
        printk(KERN_INFO "[pcbuf] producer paused=1\n");
    }
    else {
        printk(KERN_INFO "[pcbuf] producer paused=0\n");
    }
    return sub_producer_pause;
}

// SW3 입력 시 소비자 일시정지 상태를 반전
static int pcbuf_consumer_toggle(void) {
    unsigned long flags;
    int sub_consumer_pause;

    spin_lock_irqsave(&pcbuf_lock, flags);
    if (consumer_pause == 0) {
        consumer_pause = 1;
    }
    else {
        consumer_pause = 0;
    }
    // 변경된 상태를 복사한 뒤 소비자 대기 큐를 깨워 조건 재검사
    sub_consumer_pause = consumer_pause;
    spin_unlock_irqrestore(&pcbuf_lock, flags);
    wake_up_interruptible(&not_empty);
    if (sub_consumer_pause == 1) {
        printk(KERN_INFO "[pcbuf] consumer paused=1\n");
    }
    else {
        printk(KERN_INFO "[pcbuf] consumer paused=0\n");
    }
    return sub_consumer_pause;
}

// 긴 대기 시간을 100ms 단위로 나누어 스레드 종료 요청을 확인
static void pcbuf_sleep(int period) {
    int i;
    for (i = 0; i < period; i+=100) {
        if(kthread_should_stop()) {
            break;
        }
        msleep(100);
    }
}

static int pcbuf_producer(void *arg) {                              //생산자 스레드
    int ret = 0;
    unsigned long flags;
    int waited;

    // 종료 요청 전까지 생산 주기마다 반복
    while(!kthread_should_stop() && !stopping) {
        pcbuf_sleep(PRODUCER_PERIOD);

        // 버퍼가 가득 찼는지 확인하고 대기 횟수 증가
        while (!kthread_should_stop() && !stopping) {
            waited = 0;
            spin_lock_irqsave(&pcbuf_lock, flags);
            if (kfifo_is_full(&fifo)) {
                pwait++;
                waited = 1;
            }
            spin_unlock_irqrestore(&pcbuf_lock, flags);

            if (waited == 1) {
                printk(KERN_INFO "[pcbuf] producer waits (full)\n");
            }

            // 생산 가능 또는 종료 요청이 발생할 때까지 대기 큐에서 대기
            ret = wait_event_interruptible(not_full, pcbuf_producer_ready() || stopping || kthread_should_stop());

            // 대기 중 인터럽트가 발생하면 조건 재검사
            if (ret) {
                continue;
            }

            // 종료 요청이 없으면 데이터 삽입 시도, 성공 시 다음 생산 주기로 이동
            if(!kthread_should_stop() && !stopping) {
                if (waited == 1) {
                    printk(KERN_INFO "[pcbuf] producer wakes\n");
                }
                
                ret = kfifo_pcbuf_init(0, NULL, NULL);
            
                if (ret == 1) {
                    break;
                }
            }
        }
    }
       return 0;
}

static int pcbuf_consumer(void *arg) {                              //소비자 스레드
    int ret = 0;
    unsigned long flags;
    int waited;

    // 종료 요청 전까지 소비 주기마다 반복
    while(!kthread_should_stop() && !stopping) {
        pcbuf_sleep(CONSUMER_PERIOD);
        // 버퍼가 비어 있는지 확인하고 대기 횟수 증가
        while(!kthread_should_stop() && !stopping) {
            waited = 0;
            spin_lock_irqsave(&pcbuf_lock, flags);
        
            if (kfifo_is_empty(&fifo)) {
                cwait++;
                waited = 1;
            }
            spin_unlock_irqrestore(&pcbuf_lock, flags);

            if (waited == 1) {
                printk(KERN_INFO "[pcbuf] consumer waits (empty)\n");
            }

            // 소비 가능 또는 종료 요청이 발생할 때까지 대기 큐에서 대기
            ret = wait_event_interruptible(not_empty, pcbuf_consumer_ready() || stopping || kthread_should_stop());

            if (ret) {
                continue;
            }
            // 종료 요청이 없으면 데이터 추출 시도, 성공 시 다음 소비 주기로 이동
            if (!kthread_should_stop() && !stopping) {
                if (waited == 1) {
                    printk(KERN_INFO "[pcbuf] consumer wakes\n");
                }   
                ret = kfifo_pcbuf_out(0, NULL, NULL);
                if (ret == 1) {
                    break;
                }
            }
        }
    }
    return 0;
}

// 생산자와 소비자 커널 스레드 생성
static int pcbuf_thread_create(void){
    int error;
    if(producer_thread == NULL) {
        producer_thread = kthread_run(pcbuf_producer, NULL, "pcbuf_producer");         
    }

    // 생산자 스레드 생성 실패 시 오류 코드 반환
    if (IS_ERR(producer_thread)) {                                                      
        printk(KERN_ERR "producer_thread is error\n");
        error = PTR_ERR(producer_thread);
        producer_thread = NULL;
        return error;
    }
    if(consumer_thread == NULL) {
        consumer_thread = kthread_run(pcbuf_consumer, NULL, "pcbuf_consumer");
    }

    // 소비자 생성 실패 시 기존 생산자 종료 및 포인터 정리
    if(IS_ERR(consumer_thread)) {
        printk(KERN_ERR "consumer_thread is error\n");
        error = PTR_ERR(consumer_thread);
        stopping = 1;
        wake_up_interruptible(&not_full);
        wake_up_interruptible(&not_empty);

        kthread_stop(producer_thread);
        producer_thread = NULL;
        consumer_thread = NULL;
        return error;
    }
    return 0;
}

// 종료 플래그 설정 후 대기 큐를 깨우고 두 스레드 종료 요청
static void pcbuf_thread_stop(void) {
    stopping = 1;
    
    wake_up_interruptible(&not_full);
    wake_up_interruptible(&not_empty);

    if(producer_thread) {
        kthread_stop(producer_thread);
        producer_thread = NULL;
    } 

    if (consumer_thread) {
        kthread_stop(consumer_thread);
        consumer_thread = NULL;
    } 

}

// 스위치 인터럽트 처리 및 이벤트 기록
static irqreturn_t pcbuf_sw_handler(int irq, void *dev_id) {
    int i, ret, number;
    unsigned int result_fifo;
    char message[64];
    // 발생한 IRQ와 GPIO별 IRQ를 비교하여 스위치 번호 확인
    for (i = 0; i < 4; i++) {
        if (irq == gpio_to_irq(sw[i])) {
            break;
        }
    }
    switch (i) {
        // SW0: 일시정지와 관계없이 즉시 삽입 시도
        case 0:
            ret = kfifo_pcbuf_init(1, &number, &result_fifo);
            if (ret == 1) {
                snprintf(message, sizeof(message), "SW0 put #%d (level=%u)", number, result_fifo);
            }
            else {
                snprintf(message, sizeof(message), "SW0 ignored (full)");
                printk(KERN_INFO "[pcbuf] SW0 ignored (full)\n");
            }
            break;
        
        // SW1: 일시정지와 관계없이 즉시 추출 시도
        case 1:
            ret = kfifo_pcbuf_out(1, &number, &result_fifo);
            if (ret == 1) {
                snprintf(message, sizeof(message), "SW1 get #%d (level=%u)", number, result_fifo);
            }
            else {
                snprintf(message, sizeof(message), "SW1 ignored (empty)");
                printk(KERN_INFO "[pcbuf] SW1 ignored (empty)\n");
            }
            break;

        // SW2: 생산자 일시정지 또는 재개
        case 2:
            ret = pcbuf_producer_toggle();
            snprintf(message, sizeof(message), "SW2 producer paused=%d", ret);
            break;

        // SW3: 소비자 일시정지 또는 재개
        case 3:
            ret = pcbuf_consumer_toggle();
            snprintf(message, sizeof(message), "SW3 consumer paused=%d", ret);
            break;
        default:
            return IRQ_NONE;
    }
    // 처리한 스위치 이벤트를 사용자 프로그램에 전달할 FIFO에 저장
    pcbuf_event_add(message);
    return IRQ_HANDLED;
}

// 스위치 GPIO 확보 및 입력 방향 설정
static int pcbuf_sw_init(void) {
    int ret, i;

    for (i = 0; i < 4; i++) {
        ret = gpio_request(sw[i], "sw");
        // GPIO 확보 실패 시 이전에 확보한 GPIO만 반환
        if (ret < 0) {
            printk(KERN_INFO "switch_module gpio_request failed!\n");
          
        while (i > 0) {
            i--;
            gpio_free(sw[i]);
        }
        return ret;
    }
    ret = gpio_direction_input(sw[i]);

    if (ret < 0) {
        gpio_free(sw[i]);

        while(i > 0) {
            i--;
            gpio_free(sw[i]);
        }
        return ret;
    }
}
    return 0;
    
}

// 스위치 GPIO 반환
static void pcbuf_sw_free(void) {
    int i;
    for (i = 0; i < 4; i++) {
        gpio_free(sw[i]);
    }
}

// 스위치 GPIO를 IRQ로 변환하고 하강 에지 인터럽트 등록
static int pcbuf_irq_init(void) {
    int i, ret, irq;

    for (i = 0; i < 4; i++) {
        irq = gpio_to_irq(sw[i]);
       
        if (irq < 0) {
            ret = irq;

            while (i > 0) {
                i--;
                free_irq(gpio_to_irq(sw[i]), NULL);
            }
            return ret;
        }
        ret = request_irq(irq,(pcbuf_sw_handler),IRQF_TRIGGER_FALLING,"sw",NULL);

        // IRQ 등록 실패 시 앞서 등록한 IRQ 해제
        if (ret < 0) {
            while (i > 0) {
                i--;
                free_irq(gpio_to_irq(sw[i]), NULL);
            }
            return ret;
        }
    }
    return 0;
}

// 스위치 인터럽트 해제
static void pcbuf_irq_free(void) {
    int i;

    for (i = 0; i < 4; i++) {
        free_irq(gpio_to_irq(sw[i]), NULL);
    }
}

// LED GPIO 확보 및 초기 소등 상태 설정
static int pcbuf_led_init(void) {
    int i, ret;

    for (i = 0; i < 4; i++) {
        ret = gpio_request(led[i], "LED");
        if (ret < 0) {
            printk(KERN_INFO "led_module gpio_request failed!\n");
        while (i > 0) {
            i--;
            gpio_free(led[i]);
        }
        return ret;
    }
    ret = gpio_direction_output(led[i], LOW);

    if (ret < 0) {
        gpio_free(led[i]);
        
        while (i > 0) {
            i--;
            gpio_free(led[i]);
        }
        return ret;
    }
}
    return 0;
}

// 모든 LED를 소등하고 GPIO 반환
static void pcbuf_led_free(void) {
    int i;
    
    for (i = 0; i < 4; i++) {
        gpio_set_value(led[i], LOW);                          //led 끄기
        gpio_free(led[i]);                                    //led GPIO 해제
    }
}

// 버퍼에 저장된 데이터 개수만큼 LED 점등
static void pcbuf_led_control(void) {
    int i;
    unsigned int sub_fifo;
    unsigned long flags;

    // 현재 FIFO 길이를 락으로 보호하며 읽기
    spin_lock_irqsave(&pcbuf_lock, flags);
    sub_fifo = kfifo_len(&fifo);
    spin_unlock_irqrestore(&pcbuf_lock, flags);

    // FIFO 길이에 따라 LED를 순서대로 켜거나 끄기
    for (i = 0; i < 4; i++) {
        if (i < sub_fifo) {
            gpio_set_value(led[i], HIGH);
        }
        else {
            gpio_set_value(led[i], LOW);
        }
    }
}

// 모듈 적재 시 FIFO, GPIO, 문자 디바이스, IRQ, 스레드 순서로 초기화
static int pcbuf_init(void) {
    int ret;
    stopping = 0;
    ret = kfifo_pcbuf_def();
    if (ret < 0) {
        return ret;
    }
    ret = pcbuf_event_init();
    if (ret < 0) {
        goto error_event;
    }
    ret = pcbuf_led_init();
    if (ret < 0) {
        goto error_led;
    }
    ret = pcbuf_sw_init();
    if(ret < 0) {
        goto error_sw;
    }
    ret = pcbuf_device_init();
    if (ret < 0) {
        goto error_device;
    }
    ret = pcbuf_irq_init();
    if(ret < 0) {
        goto error_irq;
    }
    ret = pcbuf_thread_create();
    if (ret < 0) {
        goto error_thread;
    }
    printk(KERN_INFO "[pcbuf] loaded\n");

    return 0;

// 초기화 실패 시 이미 확보한 자원을 역순으로 해제
error_thread:
    pcbuf_irq_free();
error_irq:
    pcbuf_device_free();
error_device:
    pcbuf_sw_free();
error_sw:
    pcbuf_led_free();
error_led:
    pcbuf_event_free();
error_event:
    kfifo_pcbuf_free();

    return ret;
}

// 모듈 제거 시 인터럽트와 스레드를 정리한 뒤 나머지 자원 반환
static void pcbuf_exit(void) {
    pcbuf_irq_free();
    pcbuf_thread_stop();
    pcbuf_device_free();
    pcbuf_sw_free();
    pcbuf_led_free();
    pcbuf_event_free();
    kfifo_pcbuf_free();

    printk(KERN_INFO "[pcbuf] unloaded\n");
}

// 모듈 적재 및 제거 함수 등록
module_init(pcbuf_init);
module_exit(pcbuf_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("PCBUF Producer COnsumer Driver");