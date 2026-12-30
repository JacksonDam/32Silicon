#ifndef S32_THREAD_ALERT_H
#define S32_THREAD_ALERT_H

#import <Cocoa/Cocoa.h>

void s32_not_loaded_alert(const char *why);

/* 0 to 2: the button that was pressed */
int s32_thread_alert(NSString *title, NSString *detail, NSArray *buttons, int style);

/* the class to use instead of NSAlert when a thread other than the main one sends it this */
Class s32_thread_alert_class(SEL sel);

#endif
