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

#define DEV_MAJOR_NUMBER 234
#define DEV_NAME "doorlock"
#define LOCKED 0
#define OPEN 1
#define ERROR 2
#define BLOCKED 3
#define HIGH    1
#define LOW     0

static DEFINE_SPINLOCK(doorlock_lock);
static int state = LOCKED;
static int pin[4] = {1, 2, 0, 3};
static int input[4] = {0, 0, 0, 0};
static int digits = 0;
static int errors = 0;

static unsigned long last_input = 0;
static unsigned long expire_time = 0;                       //타이머 만료 시각 저장

static struct timer_list doorlock_timer;

int led[4] = {23, 24, 25, 1};
int sw[4] = {4, 17, 27, 22};
int sw_irq[4];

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

static int check_pin(void) {
    int i;
    for (i = 0; i < 4; i++) {
        if (pin[i] != input[i]) {
            return 0;
        }
    }
    return 1;
}

static void clear_input(void) {
    int i;

    for (i = 0; i < 4; i++) {
        input[i] = 0;
    }
    digits = 0;
}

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

static irqreturn_t irq_handler(int irq, void *dev_id) {
    int digit;
    unsigned long flags;
    int curr_state;
    int curr_errors;
    int curr_digits;
    int timeout = 0;

    digit = (int)(long)dev_id;

    spin_lock_irqsave(&doorlock_lock, flags);

    if (state != LOCKED) {
        curr_state = state;
        spin_unlock_irqrestore(&doorlock_lock, flags);
        printk(KERN_INFO "[doorlock] digit=%d ignored (%s)\n" ,digit, state_name(curr_state));
        return IRQ_HANDLED;
    }

    if (digits > 0 && jiffies - last_input >= HZ * 5) {
        clear_input();
         timeout = 1;
    }

    input[digits] = digit;
    digits++;
    last_input = jiffies;

    curr_digits = digits;

    if (digits == 4) {
        if (check_pin() == 1) {
            errors = 0;
            state = OPEN;
            clear_input();

        }
        else {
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

        case LOCKED : 
            expire_time = last_input + HZ * 5;
            mod_timer(&doorlock_timer, expire_time);
            break;
    }

    curr_state = state;
    curr_errors = errors;
    spin_unlock_irqrestore(&doorlock_lock, flags);

    if (timeout == 1) {
        printk(KERN_INFO "[doorlock] input cleared (timeout)\n");
    }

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
    if (curr_state != LOCKED) {
        set_leds(curr_state);
    }

    return IRQ_HANDLED;
}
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

        case LOCKED :
            if(digits > 0 && jiffies - last_input >= HZ * 5) {
                clear_input();
                timeout = 1;
            }
            break;
    }

    curr_state = state;
    spin_unlock_irqrestore(&doorlock_lock, flags);

    if (prev_state != curr_state) {
        printk(KERN_INFO "[doorlock] state %s -> %s (TIMEOUT)\n", state_name(prev_state), state_name(curr_state));

        set_leds(curr_state);
    }

    if (timeout == 1) {
        printk(KERN_INFO "[doorlock] input cleared (timeout)\n");
    }
}

static ssize_t doorlock_read(struct file *file, char *buf, size_t length, loff_t *ofs) {
    int curr_state;
    int curr_digits;
    int curr_errors;
    int remain = 0;
    int len;
    unsigned long flags;
    unsigned long now;
    char read_buf[128];

    spin_lock_irqsave(&doorlock_lock, flags);
    curr_state = state;
    curr_digits = digits;
    curr_errors = errors;
    now = jiffies;

    if (state == OPEN || state == BLOCKED) {
        if (time_before(now, expire_time)) {
            remain = (expire_time - now) / HZ;
        }
    }
    spin_unlock_irqrestore(&doorlock_lock, flags);

    len = sprintf(read_buf, "state=%s digits=%d errors=%d remain=%d\n",state_name(curr_state), curr_digits, curr_errors, remain);

    if (*ofs < 0) {
        return -EINVAL;
    }

    if (*ofs >= len) {
        return 0;
    }

    if (length > len - *ofs) {
        length = len - *ofs;
    }

    if (copy_to_user(buf, read_buf + *ofs, length)) {
        return -EFAULT;
    }

    *ofs += length;
    return length;
}

static ssize_t doorlock_write(struct file *file,const char *buf, size_t length, loff_t *ofs) {
    char write_buf[32];
    char command[8] = "setpin ";
    int new_pin[4];
    int i;
    unsigned long flags;

    if (length >= sizeof(write_buf)) {
        printk(KERN_INFO "[doorlock] setpin rejected\n");
        return -EINVAL;
    }

    if (copy_from_user(write_buf, buf, length)) {
        return -EFAULT;
    }
    
    write_buf[length] = '\0';

    if (length != 11) {
        printk(KERN_INFO "[doorlock] setpin rejected\n");
        return -EINVAL;
    }

    for (i = 0; i < 7; i++) {
        if (command[i] != write_buf[i]) {
            printk(KERN_INFO "[doorlock] setpin rejected\n");
            return -EINVAL;
        }
    }

    for (i = 0; i < 4; i++) {
        if (write_buf[i + 7] < '0' || write_buf[i + 7] > '3') {
            printk(KERN_INFO "[doorlock] setpin rejected\n");
            return -EINVAL;
        }
        new_pin[i] = write_buf[i + 7] - '0';
    }

    spin_lock_irqsave(&doorlock_lock, flags);
    if (state != LOCKED || digits != 0 || errors != 0) {
        spin_unlock_irqrestore(&doorlock_lock, flags);
        printk(KERN_INFO "[doorlock] setpin rejected\n");
        return -EINVAL;
    }

    for (i = 0; i < 4; i++) {
        pin[i] = new_pin[i];
    }
     spin_unlock_irqrestore(&doorlock_lock, flags);
     printk(KERN_INFO "[doorlock] pin changed\n");
    
     
     return length;
}

static struct file_operations doorlock_fops = {
    .owner = THIS_MODULE,
    .read = doorlock_read,
    .write = doorlock_write,
};

static int __init doorlock_init(void) {
    int i;
    int ret;
    int led_count = 0;
    int sw_count = 0;
    int irq_count = 0;
    int led_output_count = 0;

    timer_setup(&doorlock_timer, doorlock_timer_cb, 0);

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

    for (i = 0; i < 4; i++) {
        sw_irq[i] = gpio_to_irq(sw[i]);
        if (sw_irq[i] < 0) {
            printk(KERN_INFO "[doorlock] gpio_to_irq failed\n");
            ret = sw_irq[i];
            goto fail;
        }
    }

    for (i = 0; i < 4; i++) {
        ret = request_irq(sw_irq[i], irq_handler, IRQF_TRIGGER_RISING, DEV_NAME, (void *)(long)i);
        if (ret < 0) {
            printk(KERN_INFO "[doorlock] request_irq failed\n");
            goto fail;
        }
        irq_count++;
    }

    ret = register_chrdev(DEV_MAJOR_NUMBER, DEV_NAME, &doorlock_fops);

    if (ret < 0) {
        printk(KERN_INFO "[doorlock] register_chrdev failed\n");
        goto fail;
    }
    printk(KERN_INFO "[doorlock] loaded (pin=1203)\n");

    return 0;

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

static void __exit doorlock_exit(void) {
    int i;

    unregister_chrdev(DEV_MAJOR_NUMBER, DEV_NAME);

    for (i=0; i<4; i++) {
        free_irq(sw_irq[i], (void *)(long)i);
    }
    
    del_timer_sync(&doorlock_timer);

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

module_init(doorlock_init);
module_exit(doorlock_exit);

MODULE_LICENSE("GPL");