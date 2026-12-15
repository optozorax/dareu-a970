#include "app.h"
#define APP_TAG 0x50
#define REPORT_MS diag.interval

static int8_t scroll_limit_main(int x) {
    return x > 127 ? 127 : x < -127 ? -127 : x;
}

static int16_t accumulate(int sum) {
    return sum < -32767 ? -32767 : sum > 32767 ? 32767 : sum;
}

_Noreturn void run(void) {
    inputs_init();
    delay_us(10000);
    wheel_init();
    if (!TRIAL_MS && (switches() & 3) == 3)
        return_to_loader(); // both main buttons during boot
    bool ready = sensor_init();
    lights_init();
    controls_init(ready);
    bool sleeping = false;
    uint8_t previous = 0, sent = 0;
    Sample pending = {0};
    usb_start();
    uint32_t last = ticks, last_tx = 0;
    int8_t pending_steps = 0;
    int scroll = 0; // high-resolution units not sent yet
    unsigned spins = 0;
    for (;;) {
        heartbeat = ticks;
        usb_poll();
        // A stopped tick must not leave a development image stuck forever.
        if (++spins == 1000000)
            return_to_loader();
        int8_t step = wheel_poll();
        if (!sleeping && step)
            pending_steps = scroll_limit_main(pending_steps + step);
        if (ticks == last)
            continue;
        spins = 0;
        last = ticks;
        Sample now = {0};
        // An explicit frame capture reinitializes the sensor before returning.
        // Flag bit 1 pauses motion bursts while an experiment owns the sensor.
        ready = (diag.flags & 3) == 1;
        bool awake = usb_awake();
        lights_render(last, !awake);
        diag.scans = led_scans;
        if (usb_suspended()) {
            if (!sleeping) {
                inputs_reset(); // once: it tells the layout, which may still set the CPI
                ready = (diag.flags & 3) == 1; // and may have given the sensor back
            }
            if (!sleeping && ready)
                sensor_sleep();
            sleeping = true;
            pending = (Sample){0};
            pending_steps = scroll = 0;
            continue;
        }
        if (sleeping) {
            ready = sensor_init();
            controls_resume(ready);
            sleeping = false;
            sent = 255;
            on_suspend(false);
        }
        if (ready && sensor_motion(&now))
            ++diag.bursts;
        uint8_t raw = switches();
#ifdef WITH_WHEEL_LOG
        raw |= test_switches(last);
#endif
        now.wheel = pending_steps;
        pending_steps = 0;
        ++diag.samples;
        diag.tag = APP_TAG;
        diag.product = sensor_id;
        diag.srom = srom_id;
        diag.cpi = cpi;
        diag.switches = raw;
        diag.motions = diag.bursts;
        diag.tick16 = last >> 4;
        diag.ms = last;
        diag.x = (uint32_t)diag.x + now.x;
        diag.y = (uint32_t)diag.y + now.y;
        diag.wheel = (uint32_t)diag.wheel + now.wheel;
        diag.changes |= raw ^ previous;

        on_sample(&now, last);
        process_input(&now, raw, last);
        pending.buttons = now.buttons;
        pending.pan = scroll_limit_main(pending.pan + now.pan);
        previous = raw;
        if (now.buttons & ~sent)
            wheel_brake(); // a click ends a long coast
        scroll += wheel_smooth(now.wheel, last);
        keys_tick();
        if (keys_busy())
            pending.wheel = 0; // scrolling while a shortcut holds Ctrl would zoom
        else if (usb_fine_wheel())
            pending.wheel = scroll_limit_main(scroll);
        else
            pending.wheel = scroll_limit_main(pending.wheel + now.wheel);
        pending.x = accumulate(pending.x + now.x);
        pending.y = accumulate(pending.y + now.y);
        if (last - last_tx >= REPORT_MS &&
            // Never send an unchanged report: Windows takes each one as a person at the mouse, and
            // would not switch the screen off or go to sleep.
            (pending.buttons != sent || pending.x || pending.y || pending.wheel || pending.pan) &&
            usb_report(&pending)) {
            last_tx = last;
            sent = pending.buttons;
            scroll = usb_fine_wheel() ? scroll - pending.wheel : 0;
            pending.x = pending.y = pending.wheel = pending.pan = 0;
        }
    }
}
