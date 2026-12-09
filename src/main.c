#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <sample_usbd.h>
#include <cmsis_core.h>
#include <hal/nrf_power.h>
#include <zephyr/authentication/fido2/fido2.h>
#include <zephyr/authentication/fido2/fido2_up.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/usb/class/usbd_hid.h>
#include <zephyr/usb/usbd.h>

#include "../credentials.h"

#define BUTTON DT_NODELABEL(reset_button)
#define DOUBLE_PRESS_MS 450
#define DEBOUNCE_MS 25
#define ARM_HOLD_MS 1000
#define ARM_WINDOW_MS 1200000
#define KEYBOARD_BOOT_MARKER 0xA5
#define KEY_TAB 0x2b
#define KEY_ENTER 0x28
#define LEFT_SHIFT 0x02

static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(BUTTON, gpios);
static const struct gpio_dt_spec led_red = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
static const struct gpio_dt_spec led_green = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios);
static const struct gpio_dt_spec led_blue = GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios);
static const uint8_t report_desc[] = HID_KEYBOARD_REPORT_DESC();
UDC_STATIC_BUF_DEFINE(report, 8);
static volatile bool hid_ready;
static volatile bool armed;
static bool keyboard_mode;
static bool leds_ready;
static K_SEM_DEFINE(user_presence, 0, 1);
static atomic_t user_presence_cancelled;

int fido2_up_wait(void)
{
    int rc = k_sem_take(&user_presence, K_MSEC(CONFIG_FIDO2_UP_TIMEOUT_MS));
    if (atomic_get(&user_presence_cancelled) != 0) {
        return -ECANCELED;
    }
    return rc == 0 ? 0 : -ETIMEDOUT;
}

void fido2_up_reset(void)
{
    atomic_clear(&user_presence_cancelled);
    k_sem_reset(&user_presence);
}

void fido2_up_cancel(void)
{
    atomic_set(&user_presence_cancelled, 1);
    k_sem_give(&user_presence);
}

static void switch_mode(bool to_keyboard)
{
    /* GPREGRET2 survives a software reset. Clear it at the next boot so
     * unplugging or an unexpected reset always returns to FIDO mode. */
    NRF_POWER->GPREGRET2 = to_keyboard ? KEYBOARD_BOOT_MARKER : 0;
    NVIC_SystemReset();
}

static void update_status_leds(void)
{
    if (leds_ready) {
        gpio_pin_set_dt(&led_red, 0);
        gpio_pin_set_dt(&led_green, 0);
        gpio_pin_set_dt(&led_blue, keyboard_mode && hid_ready && armed ? 1 : 0);
    }
}

static void failure_blink(unsigned int count)
{
    while (true) {
        if (leds_ready) {
            gpio_pin_set_dt(&led_red, 0);
            gpio_pin_set_dt(&led_green, 0);
            gpio_pin_set_dt(&led_blue, 0);
        }
        k_msleep(700);
        for (unsigned int i = 0; i < count; i++) {
            if (leds_ready) {
                gpio_pin_set_dt(&led_red, 1);
            }
            k_msleep(180);
            if (leds_ready) {
                gpio_pin_set_dt(&led_red, 0);
            }
            k_msleep(180);
        }
    }
}

/* A FIDO initialization failure may return a PSA status rather than errno.
 * Show its absolute decimal value as blue hundreds, green tens, red units. */
static void failure_code(int error)
{
    unsigned int code = error < 0 ? (unsigned int)(-(int64_t)error) : (unsigned int)error;
    unsigned int digits[] = { (code / 100) % 10, (code / 10) % 10, code % 10 };
    const struct gpio_dt_spec *leds[] = { &led_blue, &led_green, &led_red };

    while (true) {
        for (unsigned int color = 0; color < 3; color++) {
            for (unsigned int i = 0; i < digits[color]; i++) {
                gpio_pin_set_dt(leds[color], 1);
                k_msleep(180);
                gpio_pin_set_dt(leds[color], 0);
                k_msleep(180);
            }
            k_msleep(500);
        }
        k_msleep(1000);
    }
}

static void interface_ready(const struct device *dev, bool ready)
{
    ARG_UNUSED(dev);
    hid_ready = ready;
    update_status_leds();
}

static int get_report(const struct device *dev, uint8_t type, uint8_t id,
                      uint16_t len, uint8_t *buf)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(type);
    ARG_UNUSED(id);
    ARG_UNUSED(len);
    ARG_UNUSED(buf);
    return 0;
}

static int set_report(const struct device *dev, uint8_t type, uint8_t id,
                      uint16_t len, const uint8_t *buf)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(type);
    ARG_UNUSED(id);
    ARG_UNUSED(len);
    ARG_UNUSED(buf);
    return 0;
}

static void set_protocol(const struct device *dev, uint8_t protocol)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(protocol);
}

static struct hid_device_ops hid_ops = {
    .iface_ready = interface_ready,
    .get_report = get_report,
    .set_report = set_report,
    .set_protocol = set_protocol,
};

static void usb_message(struct usbd_context *ctx, const struct usbd_msg *msg)
{
    if (!usbd_can_detect_vbus(ctx)) {
        return;
    }
    if (msg->type == USBD_MSG_VBUS_READY) {
        int rc = usbd_enable(ctx);
        ARG_UNUSED(rc);
    } else if (msg->type == USBD_MSG_VBUS_REMOVED) {
        (void)usbd_disable(ctx);
        armed = false;
        hid_ready = false;
        update_status_leds();
    }
}

/* USB HID key positions for a US keyboard layout. */
static bool ascii_key(char c, uint8_t *modifier, uint8_t *key)
{
    const char *plain = "1234567890-=[]\\;',./`";
    const char *shift = "!@#$%^&*()_+{}|:\"<>?~";
    const uint8_t symbols[] = {
        0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
        0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x33, 0x34, 0x36, 0x37, 0x38, 0x35
    };
    if (c >= 'a' && c <= 'z') {
        *key = 4 + c - 'a';
        *modifier = 0;
        return true;
    }
    if (c >= 'A' && c <= 'Z') {
        *key = 4 + c - 'A';
        *modifier = LEFT_SHIFT;
        return true;
    }
    if (c == ' ') {
        *key = 0x2c;
        *modifier = 0;
        return true;
    }
    if (c == '#') {
        /* UK keyboard: the dedicated #/~ key beside Enter. */
        *key = 0x32;
        *modifier = 0;
        return true;
    }
    const char *p = strchr(plain, c);
    if (p == NULL) {
        p = strchr(shift, c);
        if (p == NULL) {
            return false;
        }
        *modifier = LEFT_SHIFT;
        /* Shifted symbols correspond to the same key positions. */
        *key = symbols[p - shift];
        return true;
    }
    *modifier = 0;
    *key = symbols[p - plain];
    return true;
}

static bool next_key(const char **text, uint8_t *modifier, uint8_t *key)
{
    const unsigned char *p = (const unsigned char *)*text;
    if (p[0] == 0xc2 && p[1] == 0xa3) {
        /* Compatibility with the current config: £ was entered to mean #. */
        *modifier = 0;
        *key = 0x32;
        *text += 2;
        return true;
    }
    if (!ascii_key(**text, modifier, key)) {
        return false;
    }
    (*text)++;
    return true;
}

static bool valid_text(const char *text)
{
    uint8_t modifier, key;
    if (text[0] == '\0') {
        return false;
    }
    while (*text != '\0') {
        if (!next_key(&text, &modifier, &key)) {
            return false;
        }
    }
    return true;
}

static int send_key(const struct device *hid, uint8_t modifier, uint8_t key)
{
    const bool control_key = key == KEY_TAB || key == KEY_ENTER;
    const int copies = control_key ? 3 : 1;
    int rc;

    if (control_key) {
        k_msleep(80);
    }
    memset(report, 0, sizeof(report));
    report[0] = modifier;
    report[2] = key;
    for (int i = 0; i < copies; i++) {
        rc = hid_device_submit_report(hid, sizeof(report), report);
        if (rc != 0) {
            return rc;
        }
        k_msleep(control_key ? 10 : 15);
    }
    memset(report, 0, sizeof(report));
    for (int i = 0; i < copies; i++) {
        rc = hid_device_submit_report(hid, sizeof(report), report);
        if (rc != 0) {
            return rc;
        }
        k_msleep(control_key ? 35 : 40);
    }
    return 0;
}

static bool send_text(const struct device *hid, const char *text)
{
    uint8_t modifier, key;
    while (*text != '\0' && hid_ready) {
        if (!next_key(&text, &modifier, &key)) {
            return false;
        }
        if (send_key(hid, modifier, key) != 0) {
            return false;
        }
    }
    return hid_ready;
}

static void send_single_tap(const struct device *hid)
{
    if (!hid_ready || !valid_text(PASSWORD)) {
        if (leds_ready) {
            gpio_pin_set_dt(&led_blue, 0);
            gpio_pin_set_dt(&led_red, 1);
            k_msleep(300);
            update_status_leds();
        }
        return;
    }
    if (leds_ready) {
        gpio_pin_set_dt(&led_blue, 0);
        gpio_pin_set_dt(&led_green, 1);
    }
    if (send_text(hid, PASSWORD)) {
        (void)send_key(hid, 0, KEY_ENTER);
    }
    update_status_leds();
}

static void send_double_tap(const struct device *hid)
{
    if (!hid_ready || !valid_text(USERNAME) || !valid_text(PASSWORD)) {
        if (leds_ready) {
            gpio_pin_set_dt(&led_blue, 0);
            gpio_pin_set_dt(&led_red, 1);
            k_msleep(300);
            update_status_leds();
        }
        return;
    }
    if (leds_ready) {
        gpio_pin_set_dt(&led_blue, 0);
        gpio_pin_set_dt(&led_green, 1);
    }
    if (send_text(hid, USERNAME) && send_key(hid, 0, KEY_TAB) == 0 &&
        send_text(hid, PASSWORD)) {
        (void)send_key(hid, 0, KEY_ENTER);
    }
    update_status_leds();
}

int main(void)
{
    keyboard_mode = NRF_POWER->GPREGRET2 == KEYBOARD_BOOT_MARKER;
    NRF_POWER->GPREGRET2 = 0;

    if (gpio_is_ready_dt(&led_red) && gpio_is_ready_dt(&led_green) &&
        gpio_is_ready_dt(&led_blue) &&
        gpio_pin_configure_dt(&led_red, GPIO_OUTPUT_INACTIVE) == 0 &&
        gpio_pin_configure_dt(&led_green, GPIO_OUTPUT_INACTIVE) == 0 &&
        gpio_pin_configure_dt(&led_blue, GPIO_OUTPUT_INACTIVE) == 0) {
        leds_ready = true;
    }

    const struct device *hid = DEVICE_DT_GET(DT_NODELABEL(hid_dev_0));
    if (!device_is_ready(hid)) {
        failure_blink(1);
    }
    if (keyboard_mode) {
        if (hid_device_register(hid, report_desc, sizeof(report_desc), &hid_ops) != 0) {
            failure_blink(2);
        }
    } else {
        int rc = fido2_init();
        if (rc != 0) {
            failure_code(rc);
        }
    }
    struct usbd_context *usb = sample_usbd_setup_device(usb_message);
    if (usb == NULL) {
        failure_blink(3);
    }
    /* Distinct PIDs prevent hosts from reusing the other mode's cached HID
     * descriptor after a software reboot. */
    if (usbd_device_set_pid(usb, keyboard_mode ? 0x0007 : 0x0012) != 0 ||
        usbd_init(usb) != 0) {
        failure_blink(3);
    }

    /* VBUS may already be high when the bootloader hands control to us. */
    int usb_rc = usbd_enable(usb);
    if (usb_rc != 0 && usb_rc != -EALREADY) {
        failure_blink(4);
    }
    /* A button configuration failure must not prevent USB enumeration. */
    if (!gpio_is_ready_dt(&button) || gpio_pin_configure_dt(&button, GPIO_INPUT) != 0) {
        failure_blink(5);
    }
    if (!keyboard_mode && fido2_start() != 0) {
        failure_blink(6);
    }

    /* The switch hold may still be down after the software reboot. Require a
     * release before accepting another hold, so one press cannot switch twice. */
    bool stable_pressed = gpio_pin_get_dt(&button) > 0;
    bool raw_pressed = stable_pressed;
    int64_t changed_at = k_uptime_get();
    int64_t first_release = -1;
    int64_t pressed_at = -1;
    int64_t armed_at = keyboard_mode ? k_uptime_get() : -1;
    bool hold_handled = stable_pressed;
    bool mode_switch_pending = false;
    armed = keyboard_mode;
    update_status_leds();
    while (true) {
        int value = gpio_pin_get_dt(&button);
        int64_t now = k_uptime_get();
        if (value < 0) {
            k_msleep(10);
            continue;
        }
        bool pressed = value != 0;
        if (keyboard_mode && armed && armed_at >= 0 &&
            now - armed_at >= ARM_WINDOW_MS &&
            !pressed && !raw_pressed && !stable_pressed && !mode_switch_pending) {
            switch_mode(false);
        }
        if (pressed != raw_pressed) {
            raw_pressed = pressed;
            changed_at = now;
        }
        if (pressed != stable_pressed && now - changed_at >= DEBOUNCE_MS) {
            stable_pressed = pressed;
            if (pressed) {
                pressed_at = now;
                hold_handled = false;
                if (keyboard_mode) {
                    armed_at = now;
                }
            } else if (mode_switch_pending) {
                /* Let the bootloader see the button released after reset. */
                k_msleep(50);
                switch_mode(!keyboard_mode);
            } else if (!keyboard_mode) {
                if (!hold_handled && pressed_at >= 0 &&
                    now - pressed_at < ARM_HOLD_MS &&
                    fido2_get_state() == FIDO2_RUNTIME_STATE_WAITING_USER_PRESENCE) {
                    k_sem_give(&user_presence);
                }
                pressed_at = -1;
            } else if (hold_handled || !armed) {
                first_release = -1;
                pressed_at = -1;
            } else {
                pressed_at = -1;
                if (first_release >= 0 && now - first_release <= DOUBLE_PRESS_MS) {
                    first_release = -1;
                    send_double_tap(hid);
                } else {
                    if (first_release >= 0) {
                        send_single_tap(hid);
                    }
                    first_release = now;
                }
            }
        }
        if (stable_pressed && pressed_at >= 0 && !hold_handled &&
            now - pressed_at >= ARM_HOLD_MS) {
            hold_handled = true;
            first_release = -1;
            mode_switch_pending = true;
            if (leds_ready) {
                gpio_pin_set_dt(&led_blue, keyboard_mode ? 0 : 1);
                gpio_pin_set_dt(&led_green, keyboard_mode ? 1 : 0);
            }
        }
        if (first_release >= 0 && now - first_release > DOUBLE_PRESS_MS &&
            !raw_pressed && !stable_pressed) {
            first_release = -1;
            send_single_tap(hid);
        }
        if (!keyboard_mode && leds_ready && !mode_switch_pending) {
            bool waiting = fido2_get_state() ==
                           FIDO2_RUNTIME_STATE_WAITING_USER_PRESENCE;
            gpio_pin_set_dt(&led_green, waiting && (now / 150) % 2 == 0);
        }
        k_msleep(5);
    }
}

