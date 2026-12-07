/*
 * Minimal native ELF crash helper for test_issue15_crash_watchdog (no /bin/sh needed).
 */
#include <unistd.h>

int main(void) {
    const char msg[] = "CRASH_LOOP_ERR\n";
    (void)write(STDERR_FILENO, msg, sizeof(msg) - 1U);
    return 2;
}
