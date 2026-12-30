// updatenotes.m - the release description in the Launcher's update alert (src/launcher/update.m) as text.
// clang -fobjc-arc -framework Cocoa -o /tmp/updatenotes tests/updatenotes.m && /tmp/updatenotes
#include "../src/launcher/update.m"

static int failed;

static void check(NSString *name, NSString *body, NSString *expected) {
    NSString *got = bhReleaseNotes(body).string;
    BOOL ok = got == expected || [got isEqualToString:expected];
    if (!ok) failed = 1;
    printf("%s %s\n", ok ? "ok" : "FAILED", name.UTF8String);
    if (!ok) printf("  got: %s\n", got.debugDescription.UTF8String);
}

int main(void) {
    @autoreleasepool {
        check(@"1.1.2's form",
            @"This release:\r\n- Issue with \"amfi_get_out_of_my_way=1\" (Issue #12)\r\n\r\nUse the auto-updater or package below to install:",
            @"This release:\n•\tIssue with \"amfi_get_out_of_my_way=1\" (Issue #12)");
        check(@"line in the middle, bold", @"a\n**Use the auto-updater or package below to install:** \nb", @"a\nb");
        check(@"line within a sentence stays", @"Do not use the auto-updater or package below to install: x",
            @"Do not use the auto-updater or package below to install: x");
        check(@"only the line", @"Use the auto-updater or package below to install:", nil);
        check(@"empty", @"", nil);
        check(@"blank", @" \r\n\r\n", nil);
        check(@"markdown", @"## New\n* **bold** and *it* `co_de`\n  - sub\n> quote\n---\n1. one",
            @"New\n•\tbold and it co_de\n•\tsub\nquote\n1. one");
        check(@"code block", @"```sh\n# a **b**\n```", @"# a **b**");
        check(@"html", @"<!-- a\nb -->x<br>y <b>z</b>", @"x\ny z");
        check(@"link and image", @"[words](https://example.com/a) ![alt](https://example.com/b.png)", @"words alt");
        NSAttributedString *n =
            bhReleaseNotes(@"[a](https://example.com) ![b](https://example.com/b.png) https://example.com");
        [n enumerateAttributesInRange:NSMakeRange(0, n.length)
                              options:0
                           usingBlock:^(NSDictionary *d, NSRange r, BOOL *stop) {
                             if (d[NSLinkAttributeName] || d[NSAttachmentAttributeName] || d.count > 3) {
                                 failed = 1;
                                 printf("FAILED text only\n");
                             }
                           }];
        NSString *big = [@"" stringByPaddingToLength:200001 withString:@"- <!-- 🎄é*[\n" startingAtIndex:0];
        NSDate *t = [NSDate date];
        NSUInteger length = bhReleaseNotes(big).length;
        NSTimeInterval took = -[t timeIntervalSinceNow];
        BOOL ok = length > 0 && length < 2 * kBHMaxNotesLength && took < 2;
        if (!ok) failed = 1;
        printf("%s very long: %lu characters, %.2f s\n", ok ? "ok" : "FAILED", (unsigned long)length, took);
        return failed;
    }
}
