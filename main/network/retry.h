#pragma once

// Delay before retrying a failed connection. A working link resets the counter.
static inline unsigned retry_delay_ms(unsigned *step)
{
    unsigned delay = 1000U << *step;
    if (*step < 3)
        ++*step;
    return delay;
}
