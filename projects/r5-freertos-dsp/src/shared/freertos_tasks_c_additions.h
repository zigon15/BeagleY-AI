/* Included by tasks.c so the idle hook can use the scheduler's own estimate.
 * The default TI hooks sleep before FreeRTOS can suppress the next tick. */
void vApplicationLoadHook(void);

void vApplicationIdleHook(void)
{
    vApplicationLoadHook();
    taskENTER_CRITICAL();
    if (prvGetExpectedIdleTime() < configEXPECTED_IDLE_TIME_BEFORE_SLEEP)
        ticklessWaitForInterrupt();
    taskEXIT_CRITICAL();
}
