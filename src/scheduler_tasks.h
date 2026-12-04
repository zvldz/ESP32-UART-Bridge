#ifndef SCHEDULER_TASKS_H
#define SCHEDULER_TASKS_H

// CRITICAL: DO NOT REMOVE - Required for TaskScheduler to avoid multiple definition errors
#define _TASK_INLINE inline

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wvolatile"
//#pragma GCC diagnostic ignored "-Wdeprecated-volatile"
#include <TaskScheduler.h>
#pragma GCC diagnostic pop

// Global scheduler instance
extern Scheduler taskScheduler;

// LED monitor task - can be controlled from other modules
extern Task tLedMonitor;

// Initialize the task scheduler
void initializeScheduler();

// Task control functions
void enableStandaloneTasks();      // Enable tasks for standalone mode
void enableNetworkTasks(bool temporaryNetwork);  // Enable tasks for network mode
void disableNetworkTasks();           // Disable network-only tasks before WiFi shutdown

// WiFi timeout control
void startWiFiTimeout();
void cancelWiFiTimeout();
void resetWiFiTimeout();  // Restart the timeout of a temporary network (Client-mode activity)

// Scheduled reboot
void scheduleReboot(unsigned long delayMs = 3000);
// Deferred like scheduleReboot so a web handler can return and its response go out
void scheduleTestCrash(unsigned long delayMs);

#endif // SCHEDULER_TASKS_H