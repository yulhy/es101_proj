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

#define PRODUCER_PERIOD 1000
#define CONSUMER_PERIOD 2000
#define BUFFER_SIZE 4
#define HIGH 1
#define LOW  0
#define EVENT_SIZE 20
#define DEV_MAJOR_NUMBER 235
#define DEV_NAME "pcbuf"

static DECLARE_WAIT_QUEUE_HEAD(not_full);
static DECLARE_WAIT_QUEUE_HEAD(not_empty);
static DEFINE_SPINLOCK(pcbuf_lock);

struct task_struct *producer_thread = NULL;
struct task_struct *consumer_thread = NULL;
struct pcbuf_event {
    char message[64];
};

DECLARE_KFIFO_PTR(event_fifo, struct pcbuf_event);                  //정수형 데이터를 저장 할 FIFO 선언, 이벤트 문자열이 담긴 구조체를 저장할 FIFO 선언
DECLARE_KFIFO_PTR(fifo, int);                                       //정수형 데이터를 저장할 typed kfifo 할당 선언
    int i = 1;
    int produced = 0;
    int consumed = 0;
    int pwait = 0;
    int cwait = 0;
    int producer_pause = 0;
    int consumer_pause = 0;
    int sw[4] = {4, 17, 27, 22};
    int led[4] = {23, 24, 25, 1};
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

static int pcbuf_event_init(void) {
    int ret;
    ret = kfifo_alloc(&event_fifo, EVENT_SIZE, GFP_KERNEL);
    if (ret < 0) {
        printk(KERN_ERR "error kfifo_alloc\n");
    }
    return ret;
}

static void pcbuf_event_free(void) {
    kfifo_free(&event_fifo);
}

static void pcbuf_event_add(const char *message) {
    struct pcbuf_event event;
    unsigned long flags;
    snprintf(event.message, sizeof(event.message), "%s", message);
    spin_lock_irqsave(&pcbuf_lock, flags);
    if (kfifo_len(&event_fifo) < EVENT_SIZE) {
        kfifo_in(&event_fifo, &event, 1);
    }
    spin_unlock_irqrestore(&pcbuf_lock, flags);
}

static ssize_t pcbuf_read(struct file *file, char __user *buf, size_t length, loff_t *offset) {
    char message[2048];
    struct pcbuf_event events[EVENT_SIZE];
    unsigned long flags;
    unsigned int sub_fifo, event_count;
    int sub_produced, sub_consumed;
    int sub_pwait, sub_cwait;
    int sub_producer_pause, sub_consumer_pause;
    int count = 0;
    int j;

    if (*offset > 0) {
        return 0;
    }
    spin_lock_irqsave(&pcbuf_lock, flags);
    sub_fifo = kfifo_len(&fifo);
    sub_produced = produced;
    sub_consumed = consumed;
    sub_pwait = pwait;
    sub_cwait = cwait;
    sub_producer_pause = producer_pause;
    sub_consumer_pause = consumer_pause;

    event_count = kfifo_out(&event_fifo, events, EVENT_SIZE);
    spin_unlock_irqrestore(&pcbuf_lock, flags);

    count = scnprintf(message, sizeof(message), "level=%u produced=%d consumed=%d producer=%s consumer=%s pwait=%d cwait=%d\n",sub_fifo, sub_produced, sub_consumed, sub_producer_pause ? "paused" : "run", sub_consumer_pause ? "paused" : "run", sub_pwait, sub_cwait);

    for (j = 0; j < event_count; j++) {
        count += scnprintf(message + count, sizeof(message) - count, "%s\n", events[j].message);
    }
    if (length < count) {
        return -EINVAL;
    }
    if (copy_to_user(buf, message, count)) {
        return -EFAULT;
    }
    *offset += count;

    return count;
}

static struct file_operations pcbuf_fops = {
    .owner = THIS_MODULE,
    .read = pcbuf_read,
};

static int pcbuf_device_init(void) {
    int ret;
    ret = register_chrdev(DEV_MAJOR_NUMBER, DEV_NAME, &pcbuf_fops);
    if(ret < 0) {
        printk(KERN_ERR "pcbuf register_chrdev failed!\n");
        return ret;
    }
    return 0;
}

static void pcbuf_device_free(void) {
    unregister_chrdev(DEV_MAJOR_NUMBER, DEV_NAME);
}

static int kfifo_pcbuf_init(int manual, int *number, unsigned int *result_fifo) {                                 //데이터 삽입
    int ret = 0;
    unsigned long flags;
    unsigned int sub_fifo;                                          //kfifo_len()은 unsigned int를 반환
    int sub_i;
    spin_lock_irqsave(&pcbuf_lock, flags);
    if (!kfifo_is_full(&fifo) && (manual == 1 || producer_pause == 0)) {
        ret = kfifo_in(&fifo, &i, 1);
        if (ret == 1) {
            sub_fifo = kfifo_len(&fifo);
            sub_i = i;
            ++i;
            ++produced;
            if (number != NULL) {
                *number = sub_i;
            }
            if (result_fifo != NULL) {
                *result_fifo = sub_fifo;
            }
        }
    }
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
    spin_lock_irqsave(&pcbuf_lock, flags);
    if (!kfifo_is_empty(&fifo) && (manual == 1 || consumer_pause == 0)) {
        ret = kfifo_out(&fifo, &val, 1);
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

static int pcbuf_is_full(void) {
    int ret = 0;
    unsigned long flags;

    spin_lock_irqsave(&pcbuf_lock, flags);
    ret = kfifo_is_full(&fifo);
    spin_unlock_irqrestore(&pcbuf_lock, flags);

    return ret;
}

static int pcbuf_is_empty(void) {
    int ret = 0;
    unsigned long flags;

    spin_lock_irqsave(&pcbuf_lock, flags);
    ret = kfifo_is_empty(&fifo);
    spin_unlock_irqrestore(&pcbuf_lock, flags);

    return ret;
}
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

    while(!kthread_should_stop() && !stopping) {
        pcbuf_sleep(PRODUCER_PERIOD);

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

            ret = wait_event_interruptible(not_full, pcbuf_producer_ready() || stopping || kthread_should_stop());

            if (ret) {
                continue;
            }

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

    while(!kthread_should_stop() && !stopping) {
        pcbuf_sleep(CONSUMER_PERIOD);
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

            ret = wait_event_interruptible(not_empty, pcbuf_consumer_ready() || stopping || kthread_should_stop());

            if (ret) {
                continue;
            }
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

static int pcbuf_thread_create(void){
    int error;
    if(producer_thread == NULL) {
        producer_thread = kthread_run(pcbuf_producer, NULL, "pcbuf_producer");         
    }

    if (IS_ERR(producer_thread)) {                                                      
        printk(KERN_ERR "producer_thread is error\n");
        error = PTR_ERR(producer_thread);
        producer_thread = NULL;
        return error;
    }
    if(consumer_thread == NULL) {
        consumer_thread = kthread_run(pcbuf_consumer, NULL, "pcbuf_consumer");
    }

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

static irqreturn_t pcbuf_sw_handler(int irq, void *dev_id) {
    int i, ret, number;
    unsigned int result_fifo;
    char message[64];
    for (i = 0; i < 4; i++) {
        if (irq == gpio_to_irq(sw[i])) {
            break;
        }
    }
    switch (i) {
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

        case 2:
            ret = pcbuf_producer_toggle();
            snprintf(message, sizeof(message), "SW2 producer paused=%d", ret);
            break;

        case 3:
            ret = pcbuf_consumer_toggle();
            snprintf(message, sizeof(message), "SW3 consumer paused=%d", ret);
            break;
        default:
            return IRQ_NONE;
    }
    pcbuf_event_add(message);
    return IRQ_HANDLED;
}

static int pcbuf_sw_init(void) {
    int ret, i;

    for (i = 0; i < 4; i++) {
        ret = gpio_request(sw[i], "sw");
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

static void pcbuf_sw_free(void) {
    int i;
    for (i = 0; i < 4; i++) {
        gpio_free(sw[i]);
    }
}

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

static void pcbuf_irq_free(void) {
    int i;

    for (i = 0; i < 4; i++) {
        free_irq(gpio_to_irq(sw[i]), NULL);
    }
}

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

static void pcbuf_led_free(void) {
    int i;
    
    for (i = 0; i < 4; i++) {
        gpio_set_value(led[i], LOW);                          //led 끄기
        gpio_free(led[i]);                                    //led GPIO 해제
    }
}

static void pcbuf_led_control(void) {
    int i;
    unsigned int sub_fifo;
    unsigned long flags;

    spin_lock_irqsave(&pcbuf_lock, flags);
    sub_fifo = kfifo_len(&fifo);
    spin_unlock_irqrestore(&pcbuf_lock, flags);

    for (i = 0; i < 4; i++) {
        if (i < sub_fifo) {
            gpio_set_value(led[i], HIGH);
        }
        else {
            gpio_set_value(led[i], LOW);
        }
    }
}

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

module_init(pcbuf_init);
module_exit(pcbuf_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("PCBUF Producer COnsumer Driver");