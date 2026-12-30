/* encq: lossy and strict conversions through CF/NS encodings, one character at a time */
#import <Foundation/Foundation.h>

static void hex(NSData *d) {
    const unsigned char *b = [d bytes];
    NSUInteger i;
    for (i = 0; i < [d length]; i++) printf("%02x", b[i]);
}

int main(void) {
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSString *chars[] = {@"Å", @"Å", @"ö", @"日", @"¥", @"‾", @"～", @"〜", @"‖", @"−", @"é", @"€", @"А", @"가", @"a"};

    struct {
        const char *n;
        NSStringEncoding e;
    } enc[] = {{"sjis", NSShiftJISStringEncoding}, {"eucjp", NSJapaneseEUCStringEncoding},
        {"iso2022jp", NSISO2022JPStringEncoding}, {"macroman", NSMacOSRomanStringEncoding},
        {"latin1", NSISOLatin1StringEncoding}, {"cp1252", NSWindowsCP1252StringEncoding},
        {"cp1251", NSWindowsCP1251StringEncoding},
        {"macjapanese", CFStringConvertEncodingToNSStringEncoding(kCFStringEncodingMacJapanese)},
        {"gb18030", CFStringConvertEncodingToNSStringEncoding(kCFStringEncodingGB_18030_2000)},
        {"big5", CFStringConvertEncodingToNSStringEncoding(kCFStringEncodingBig5)},
        {"euckr", CFStringConvertEncodingToNSStringEncoding(kCFStringEncodingEUC_KR)},
        {"koi8r", CFStringConvertEncodingToNSStringEncoding(kCFStringEncodingKOI8_R)}};

    int i, k;
    for (k = 0; k < (int)(sizeof enc / sizeof enc[0]); k++) {
        printf("%-11s", enc[k].n);
        for (i = 0; i < 15; i++) {
            NSData *s = [chars[i] dataUsingEncoding:enc[k].e], *l = [chars[i] dataUsingEncoding:enc[k].e
                                                                           allowLossyConversion:YES];
            printf(" %s", s ? "" : "!");
            hex(l);
        }
        printf("\n");
    }
    {
        const char sj[] = "\x82\xa0\x93\xfa\x96\x7b\x5c\x7e\x81\x60\x81\x5f\x87\x40";
        NSString *s = [[NSString alloc] initWithBytes:sj length:sizeof sj - 1 encoding:NSShiftJISStringEncoding];
        printf("sjis decode len %lu:", (unsigned long)[s length]);
        for (i = 0; i < (int)[s length]; i++) printf(" %04x", [s characterAtIndex:i]);
        printf("\n");
    }
    printf("sjis name %s iana %s\n", [[NSString localizedNameOfStringEncoding:NSShiftJISStringEncoding] UTF8String],
        [(NSString *)CFStringConvertEncodingToIANACharSetName(
            CFStringConvertNSStringEncodingToEncoding(NSShiftJISStringEncoding)) UTF8String]);
    printf("available encodings %d\n", (int)({
        const NSStringEncoding *p = [NSString availableStringEncodings];
        int n = 0;
        while (*p++) n++;
        n;
    }));
    [pool release];
    return 0;
}
