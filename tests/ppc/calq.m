/* calq: Calendar Store, read only - the default store opens, its calendars and an event query run (results as
   yes/nil only), a CalEvent made in memory keeps its fields. gcc -arch ppc -o calq calq.m -framework Foundation
   -framework CalendarStore */
#import <Foundation/Foundation.h>
#import <CalendarStore/CalendarStore.h>

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    CalCalendarStore *s = [CalCalendarStore defaultCalendarStore];
    NSArray *cals = [s calendars];
    CalEvent *e;
    printf("store %s calendars %s\n", s ? "open" : "nil", cals ? "list" : "nil");
    {
        NSPredicate *p = [CalCalendarStore eventPredicateWithStartDate:[NSDate dateWithTimeIntervalSinceNow:-86400]
                                                               endDate:[NSDate date]
                                                             calendars:cals ? cals : [NSArray array]];
        printf("event query %s\n", [s eventsWithPredicate:p] ? "ran" : "nil");
    }
    {
        NSPredicate *p = [CalCalendarStore taskPredicateWithCalendars:cals ? cals : [NSArray array]];
        printf("task query %s\n", [s tasksWithPredicate:p] ? "ran" : "nil");
    }
    e = [CalEvent event];
    [e setTitle:@"Probe"];
    [e setStartDate:[NSDate dateWithTimeIntervalSinceReferenceDate:273000000]];
    [e setEndDate:[NSDate dateWithTimeIntervalSinceReferenceDate:273003600]];
    printf("event %s %.0f\n", [[e title] UTF8String], [[e endDate] timeIntervalSinceDate:[e startDate]]);
    [pool release];
    return 0;
}
