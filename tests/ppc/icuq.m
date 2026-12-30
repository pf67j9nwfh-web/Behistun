/* icuq: ICU through Foundation and CoreFoundation with fixed inputs - dates in Gregorian, Hebrew, Islamic,
   Japanese, Buddhist and Chinese calendars, date formats in several locales (fixed time zone), date components
   and arithmetic across a DST change, number formats (currency, percent, scientific, spell-out) per locale,
   collation and case mapping per locale, transliteration (CFStringTransform), and string search options.
   gcc -arch ppc -O1 -o icuq icuq.m -framework Foundation */
#import <Foundation/Foundation.h>
#include <stdio.h>

static void p(const char *what, NSString *s) {
    printf("%-34s %s\n", what, [s UTF8String]);
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSDate *d = [NSDate dateWithTimeIntervalSince1970:1234567890]; /* 2009-02-13 23:31:30 UTC */
    NSTimeZone *utc = [NSTimeZone timeZoneWithName:@"UTC"], *chi = [NSTimeZone timeZoneWithName:@"America/Chicago"];
    NSArray *cals =
        [NSArray arrayWithObjects:NSGregorianCalendar, NSHebrewCalendar, NSIslamicCalendar, NSIslamicCivilCalendar,
            NSJapaneseCalendar, NSBuddhistCalendar, NSChineseCalendar, NSPersianCalendar, NSIndianCalendar, nil];
    for (NSString *ci in cals) {
        NSCalendar *c = [[[NSCalendar alloc] initWithCalendarIdentifier:ci] autorelease];
        [c setTimeZone:utc];
        NSDateComponents *k = [c components:NSEraCalendarUnit | NSYearCalendarUnit | NSMonthCalendarUnit |
                                            NSDayCalendarUnit | NSWeekdayCalendarUnit
                                   fromDate:d];
        NSDateFormatter *f = [[[NSDateFormatter alloc] init] autorelease];
        [f setCalendar:c];
        [f setTimeZone:utc];
        [f setLocale:[[[NSLocale alloc] initWithLocaleIdentifier:@"en_US"] autorelease]];
        [f setDateFormat:@"G y MMMM d EEEE"];
        printf("%-22s era %ld year %ld month %ld day %ld weekday %ld  '%s'\n", [ci UTF8String], (long)[k era],
            (long)[k year], (long)[k month], (long)[k day], (long)[k weekday], [[f stringFromDate:d] UTF8String]);
    }
    for (NSString *li in [NSArray arrayWithObjects:@"en_US", @"en_GB", @"fr_FR", @"de_DE", @"ja_JP", @"zh_CN", @"ar_EG",
             @"ru_RU", @"he_IL", @"th_TH", nil]) {
        NSDateFormatter *f = [[[NSDateFormatter alloc] init] autorelease];
        [f setLocale:[[[NSLocale alloc] initWithLocaleIdentifier:li] autorelease]];
        [f setTimeZone:chi];
        [f setDateStyle:NSDateFormatterFullStyle];
        [f setTimeStyle:NSDateFormatterShortStyle];
        NSNumberFormatter *n = [[[NSNumberFormatter alloc] init] autorelease];
        [n setLocale:[f locale]];
        [n setNumberStyle:NSNumberFormatterCurrencyStyle];
        NSNumberFormatter *pc = [[[NSNumberFormatter alloc] init] autorelease];
        [pc setLocale:[f locale]];
        [pc setNumberStyle:NSNumberFormatterPercentStyle];
        NSNumberFormatter *dc = [[[NSNumberFormatter alloc] init] autorelease];
        [dc setLocale:[f locale]];
        [dc setNumberStyle:NSNumberFormatterDecimalStyle];
        printf("%-6s %s | %s | %s | %s\n", [li UTF8String], [[f stringFromDate:d] UTF8String],
            [[n stringFromNumber:[NSNumber numberWithDouble:1234567.891]] UTF8String],
            [[pc stringFromNumber:[NSNumber numberWithDouble:0.256]] UTF8String],
            [[dc stringFromNumber:[NSNumber numberWithDouble:-9876543.21]] UTF8String]);
    }
    {
        NSNumberFormatter *n = [[[NSNumberFormatter alloc] init] autorelease];
        [n setLocale:[[[NSLocale alloc] initWithLocaleIdentifier:@"en_US"] autorelease]];
        [n setNumberStyle:NSNumberFormatterScientificStyle];
        p("scientific", [n stringFromNumber:[NSNumber numberWithDouble:123456.789]]);
        [n setNumberStyle:NSNumberFormatterSpellOutStyle];
        p("spell-out", [n stringFromNumber:[NSNumber numberWithInt:4321]]);
        [n setLocale:[[[NSLocale alloc] initWithLocaleIdentifier:@"fr_FR"] autorelease]];
        p("spell-out fr", [n stringFromNumber:[NSNumber numberWithInt:91]]);
        [n setNumberStyle:NSNumberFormatterDecimalStyle];
        NSNumber *back = [n numberFromString:@"1 234,5"];
        printf("%-34s %s\n", "parse fr '1 234,5'", back ? [[back stringValue] UTF8String] : "nil");
    }
    /* across the DST change in Chicago (2009-03-08 02:00) */
    {
        NSCalendar *c = [[[NSCalendar alloc] initWithCalendarIdentifier:NSGregorianCalendar] autorelease];
        [c setTimeZone:chi];
        NSDateComponents *k = [[[NSDateComponents alloc] init] autorelease];
        [k setYear:2009];
        [k setMonth:3];
        [k setDay:7];
        [k setHour:12];
        NSDate *a = [c dateFromComponents:k];
        NSDateComponents *one = [[[NSDateComponents alloc] init] autorelease];
        [one setDay:1];
        NSDate *b = [c dateByAddingComponents:one toDate:a options:0];
        NSDateComponents *diff = [c components:NSHourCalendarUnit fromDate:a toDate:b options:0];
        printf("%-34s %.0f s, %ld hours, offset %ld -> %ld\n", "a day across DST", [b timeIntervalSinceDate:a],
            (long)[diff hour], (long)[chi secondsFromGMTForDate:a], (long)[chi secondsFromGMTForDate:b]);
        NSRange r = [c rangeOfUnit:NSDayCalendarUnit
                            inUnit:NSMonthCalendarUnit
                           forDate:[NSDate dateWithTimeIntervalSince1970:1235000000]];
        printf("%-34s %lu\n", "days in February 2009", (unsigned long)r.length);
    }
    /* collation, case, transliteration */
    {
        NSArray *w =
            [NSArray arrayWithObjects:@"äpfel", @"zebra", @"apfel", @"éclair", @"eclair", @"Zebra", @"öl", @"ol", nil];
        NSLocale *sv = [[[NSLocale alloc] initWithLocaleIdentifier:@"sv_SE"] autorelease],
                 *de = [[[NSLocale alloc] initWithLocaleIdentifier:@"de_DE"] autorelease];
        NSArray *s1 = [w sortedArrayUsingComparator:^(id a, id b) {
          return [a compare:b options:NSCaseInsensitiveSearch range:NSMakeRange(0, [a length]) locale:de];
        }];
        NSArray *s2 = [w sortedArrayUsingComparator:^(id a, id b) {
          return [a compare:b options:NSCaseInsensitiveSearch range:NSMakeRange(0, [a length]) locale:sv];
        }];
        p("sorted de", [s1 componentsJoinedByString:@" "]);
        p("sorted sv", [s2 componentsJoinedByString:@" "]);
        p("upper tr i (CF locale)", ({
            NSMutableString *m = [NSMutableString stringWithString:@"istanbul"];
            CFStringUppercase(
                (CFMutableStringRef)m, (CFLocaleRef)[[[NSLocale alloc] initWithLocaleIdentifier:@"tr_TR"] autorelease]);
            m;
        }));
        p("upper de sz", [@"straße" uppercaseString]);
        NSMutableString *t = [NSMutableString stringWithString:@"Москва 東京 Αθήνα"];
        CFStringTransform((CFMutableStringRef)t, NULL, kCFStringTransformToLatin, false);
        p("to Latin", t);
        CFStringTransform((CFMutableStringRef)t, NULL, kCFStringTransformStripCombiningMarks, false);
        p("strip marks", t);
        NSMutableString *u = [NSMutableString stringWithString:@"\\u00e9 \\U0001F600"];
        CFStringTransform((CFMutableStringRef)u, NULL, CFSTR("Hex-Any"), false);
        printf("%-34s %lu chars\n", "Hex-Any", (unsigned long)[u length]);
        NSRange r = [@"Straße" rangeOfString:@"STRASSE" options:NSCaseInsensitiveSearch];
        printf("%-34s %lu,%lu\n", "case-insensitive sz search", (unsigned long)r.location, (unsigned long)r.length);
        r = [@"résumé" rangeOfString:@"resume" options:NSDiacriticInsensitiveSearch];
        printf("%-34s %lu,%lu\n", "diacritic-insensitive search", (unsigned long)r.location, (unsigned long)r.length);
    }
    printf("done\n");
    [pool release];
    return 0;
}
