// Example event script: attach to a patch, enable Autorun, and watch the console.
// Event scripts run on the UI thread with a small time budget.

int ticks = 0;

void onTick() {
    ticks++;
    if (ticks % 120 == 0)
        println("onTick: " + ticks);
}
