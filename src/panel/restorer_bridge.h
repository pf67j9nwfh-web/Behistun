// restorer_bridge.h - Dashboard Widget Restorer integration + Snow Leopard native plugin shims
// for Behistun Panel. Uses native NSURLSession (TLS 1.3) in place of tw-fetch/mbedTLS and applies
// Dashboard Widget Restorer adapters in memory without mutating .wdgt bundles on disk.
// Restorer JS adapters in Resources/Restorer/ are MIT-licensed (Dashboard-Widget-Restorer).

#import <Cocoa/Cocoa.h>
#import <mach-o/fat.h>
#import <mach-o/loader.h>

// ---- Check whether a .widgetplugin bundle actually contains a PowerPC (CPU_TYPE_POWERPC) slice ----
static BOOL bhBinaryHasPPC(NSString *pluginBundlePath) {
    NSDictionary *pl = [NSDictionary
        dictionaryWithContentsOfFile:[pluginBundlePath stringByAppendingPathComponent:@"Contents/Info.plist"]];
    NSString *execName = pl[@"CFBundleExecutable"];
    if (!execName.length) return NO;
    NSString *bin =
        [[pluginBundlePath stringByAppendingPathComponent:@"Contents/MacOS"] stringByAppendingPathComponent:execName];
    NSData *d = [NSData dataWithContentsOfFile:bin options:NSDataReadingMappedIfSafe error:nil];
    if (d.length < 8) return NO;
    const uint32_t *u = (const uint32_t *)d.bytes;
    uint32_t magic = u[0];
    if (magic == MH_MAGIC) return u[1] == CPU_TYPE_POWERPC;
    if (magic == MH_CIGAM) return OSSwapBigToHostInt32(u[1]) == CPU_TYPE_POWERPC;
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        uint32_t n = (magic == FAT_CIGAM) ? OSSwapBigToHostInt32(u[1]) : u[1];
        if (n > 32 || d.length < sizeof(struct fat_header) + n * sizeof(struct fat_arch)) return NO;
        const struct fat_arch *a = (const struct fat_arch *)((const uint8_t *)d.bytes + sizeof(struct fat_header));
        for (uint32_t i = 0; i < n; i++) {
            uint32_t ct = (magic == FAT_CIGAM) ? OSSwapBigToHostInt32(a[i].cputype) : a[i].cputype;
            if (ct == CPU_TYPE_POWERPC) return YES;
        }
    }
    return NO;
}

static NSString *bhRestorerModuleForWidget(NSString *bid, NSString *wdgtPath);

static BOOL bhWidgetNeedsPPC(NSString *wdgtPath, NSDictionary *info) {
    // Apple's Translation, Unit Converter and Business: their services are gone, and the adapters that replace those
    // work on this side (Snow Leopard's copies have no PowerPC code, Tiger's and Leopard's do)
    if (bhRestorerModuleForWidget(info[@"CFBundleIdentifier"], wdgtPath)) return NO;
    NSString *plugin = info[@"Plugin"];
    if (plugin.length > 0) {
        NSString *p = [wdgtPath stringByAppendingPathComponent:plugin];
        if ([[NSFileManager defaultManager] fileExistsAtPath:p] && bhBinaryHasPPC(p)) return YES;
    }
    // NPAPI internet plugins (e.g. Unity Web Player in Crashdrive3D) require PowerPC WebKit
    if ([info[@"AllowInternetPlugins"] boolValue]) {
        NSString *mainHTML = info[@"MainHTML"] ?: @"index.html";
        NSString *html = [NSString stringWithContentsOfFile:[wdgtPath stringByAppendingPathComponent:mainHTML]
                                                   encoding:NSUTF8StringEncoding
                                                      error:nil];
        if (html &&
            ([html rangeOfString:@"application/vnd.unity" options:NSCaseInsensitiveSearch].location != NSNotFound ||
                [html rangeOfString:@"application/x-shockwave-flash" options:NSCaseInsensitiveSearch].location !=
                    NSNotFound ||
                [html rangeOfString:@"video/quicktime" options:NSCaseInsensitiveSearch].location != NSNotFound)) {
            return YES;
        }
    }
    return NO;
}

// ---- Map stock Apple widget CFBundleIdentifier to Dashboard-Widget-Restorer module name ----
static NSString *bhRestorerModuleForWidget(NSString *bid, NSString *wdgtPath) {
    if (!bid.length) return nil;
    NSString *lb = bid.lowercaseString;
    if ([lb isEqualToString:@"com.apple.widget.phonebook"]) {
        if (wdgtPath.length && [[NSFileManager defaultManager]
                                   fileExistsAtPath:[wdgtPath stringByAppendingPathComponent:@"PhoneBook.xsl"]])
            return @"Business";
        return @"Phone Book";
    }
    static NSDictionary *map;
    if (!map)
        map = @{
            @"com.apple.widget.weather" : @"Weather",
            @"com.apple.widget.stocks" : @"Stocks",
            @"com.apple.widget.unitconverter" : @"Unit Converter",
            @"com.apple.widget.skireport" : @"Ski Report",
            @"com.apple.widget.business" : @"Business",
            @"com.apple.widget.flighttracker" : @"Flight Tracker",
            @"com.apple.widget.espn" : @"ESPN",
            @"com.apple.widget.translation" : @"Translation",
            @"com.apple.widget.google" : @"Google",
            @"com.apple.widget.movies" : @"Movies",
            @"com.apple.widget.cinema" : @"Movies",
            @"com.apple.widget.people" : @"People",
        };
    return map[lb];
}

static NSString *bhRestorerDir(void) {
    return [[[NSBundle mainBundle] resourcePath] stringByAppendingPathComponent:@"Restorer"];
}

static NSString *bhWidgetResourcesDir(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    for (NSString *p in @[
             @"/Library/Behistun/System/Library/WidgetResources",
             @"/Library/Behistun/Leopard/System/Library/WidgetResources",
             [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Behistun/System/Library/WidgetResources"],
             @"/System/Library/WidgetResources",
         ]) {
        if ([fm fileExistsAtPath:p]) return p;
    }
    return nil;
}

static NSString *bhTWCachesDir(void) {
    NSString *d = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Caches/TigerWidgets"];
    [[NSFileManager defaultManager] createDirectoryAtPath:d
                              withIntermediateDirectories:YES
                                               attributes:@{
                                                   NSFilePosixPermissions : @0700
                                               }
                                                    error:nil];
    return d;
}

static NSString *bhTWAppSupportDir(void) {
    NSString *d = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/TigerWidgets"];
    [[NSFileManager defaultManager] createDirectoryAtPath:d
                              withIntermediateDirectories:YES
                                               attributes:@{
                                                   NSFilePosixPermissions : @0700
                                               }
                                                    error:nil];
    return d;
}

static NSString *bhReadServiceKey(NSString *service) {
    NSString *p = [bhTWAppSupportDir() stringByAppendingPathComponent:[service stringByAppendingString:@".key"]];
    NSString *s = [NSString stringWithContentsOfFile:p encoding:NSUTF8StringEncoding error:nil];
    if (!s) return nil;
    s = [s stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    return s.length > 0 ? s : nil;
}

// ---- Native replacement for Dashboard-Widget-Restorer flight-key.py ----
static NSDictionary *bhHandleFlightKeyCommand(NSString *cmd) {
    if ([cmd rangeOfString:@"flight-key.py"].location == NSNotFound) return nil;
    BOOL isCinema = ([cmd rangeOfString:@" cinema"].location != NSNotFound);
    NSString *svc = isCinema ? @"cinema" : @"aviationstack";
    NSString *path = [bhTWAppSupportDir() stringByAppendingPathComponent:[svc stringByAppendingString:@".key"]];
    if ([cmd rangeOfString:@" clear"].location != NSNotFound) {
        [@"" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil];
        [[NSFileManager defaultManager] setAttributes:@{NSFilePosixPermissions : @0600} ofItemAtPath:path error:nil];
        return @{@"outputString" : @"{\"configured\":false}", @"errorString" : @"", @"status" : @0};
    }
    if ([cmd rangeOfString:@" save"].location != NSNotFound) {
        NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:@"save\\s+(?:'([^']*)'|(\\S+))"
                                                                            options:0
                                                                              error:nil];
        NSTextCheckingResult *m = [re firstMatchInString:cmd options:0 range:NSMakeRange(0, cmd.length)];
        NSString *val = @"";
        if (m) {
            NSRange r1 = [m rangeAtIndex:1], r2 = [m rangeAtIndex:2];
            if (r1.location != NSNotFound)
                val = [cmd substringWithRange:r1];
            else if (r2.location != NSNotFound)
                val = [cmd substringWithRange:r2];
        }
        val = [val stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        [val writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil];
        [[NSFileManager defaultManager] setAttributes:@{NSFilePosixPermissions : @0600} ofItemAtPath:path error:nil];
        NSString *out = [NSString stringWithFormat:@"{\"configured\":%@}", val.length ? @"true" : @"false"];
        return @{@"outputString" : out, @"errorString" : @"", @"status" : @0};
    }
    BOOL hasKey = (bhReadServiceKey(svc) != nil);
    NSString *out = [NSString stringWithFormat:@"{\"configured\":%@}", hasKey ? @"true" : @"false"];
    return @{@"outputString" : out, @"errorString" : @"", @"status" : @0};
}

// ---- In-memory Dashboard-Widget-Restorer patching for stock Apple widgets ----
static NSData *bhRestorerTransformData(NSString *module, NSString *relPath, NSString *mime, NSData *data) {
    BOOL isHTML = [mime isEqualToString:@"text/html"];
    BOOL isJS = [mime isEqualToString:@"application/javascript"];
    BOOL isCSS = [mime isEqualToString:@"text/css"];
    BOOL isXSL = [[relPath.pathExtension lowercaseString] isEqualToString:@"xsl"];
    if (!isHTML && !isJS && !isCSS && !isXSL) return data;

    NSString *text = nil;
    if (data.length >= 2) {
        const uint8_t *b = (const uint8_t *)data.bytes;
        if ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE))
            text = [[NSString alloc] initWithData:data encoding:NSUTF16StringEncoding];
    }
    if (!text) text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (!text) text = [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
    if (!text) text = [[NSString alloc] initWithData:data encoding:NSMacOSRomanStringEncoding];
    if (!text) return data;
    NSMutableString *s = [text mutableCopy];

    if (isHTML || isCSS || isJS) {
        // Rewrite file:///System/Library/WidgetResources/... and /System/Library/WidgetResources/...
        // to bhwdgt://wres/... so real AppleClasses, button/ibutton images, and .parsers load in WKWebView.
        NSRegularExpression *reW =
            [NSRegularExpression regularExpressionWithPattern:@"(?:file://)?/System/Library/WidgetResources/"
                                                      options:NSRegularExpressionCaseInsensitive
                                                        error:nil];
        [reW replaceMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:@"bhwdgt://wres/"];
    }

    if (isHTML) {
        NSRegularExpression *reSc = [NSRegularExpression regularExpressionWithPattern:@"<script\\b([^>]*?)/\\s*>"
                                                                              options:NSRegularExpressionCaseInsensitive
                                                                                error:nil];
        [reSc replaceMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:@"<script$1></script>"];
        NSRegularExpression *reCv = [NSRegularExpression regularExpressionWithPattern:@"<canvas\\b([^>]*?)/\\s*>"
                                                                              options:NSRegularExpressionCaseInsensitive
                                                                                error:nil];
        [reCv replaceMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:@"<canvas$1></canvas>"];
        NSRegularExpression *reRep =
            [NSRegularExpression regularExpressionWithPattern:@"id=['\"]apple-replace-script['\"]\\s*"
                                                      options:NSRegularExpressionCaseInsensitive
                                                        error:nil];
        [reRep replaceMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:@""];
        // Replace legacy Intel-only Dashboard <embed> input plugins (Flight Tracker comboboxes, People search fields)
        // with styled native <input> elements so WKWebView never renders "Missing Plug-in" boxes.
        if ([s rangeOfString:@"x-ftcombobox" options:NSCaseInsensitiveSearch].location != NSNotFound) {
            NSRegularExpression *reFT =
                [NSRegularExpression regularExpressionWithPattern:@"<embed\\b([^>]*x-ftcombobox[^>]*)>(?:\\s*</embed>)?"
                                                          options:NSRegularExpressionCaseInsensitive
                                                            error:nil];
            [reFT
                replaceMatchesInString:s
                               options:0
                                 range:NSMakeRange(0, s.length)
                          withTemplate:
                              @"<input type=\"text\"$1 style=\"background:transparent;color:#FFBA00;border:none;outline:none;font:10px Helvetica Neue,Helvetica;padding:1px 4px;box-sizing:border-box;width:136px;\">"];
        }
        if ([s rangeOfString:@"x-wpsearchfield" options:NSCaseInsensitiveSearch].location != NSNotFound) {
            NSRegularExpression *reWP = [NSRegularExpression
                regularExpressionWithPattern:@"<embed\\b([^>]*x-wpsearchfield[^>]*)>(?:\\s*</embed>)?"
                                     options:NSRegularExpressionCaseInsensitive
                                       error:nil];
            [reWP
                replaceMatchesInString:s
                               options:0
                                 range:NSMakeRange(0, s.length)
                          withTemplate:
                              @"<input type=\"search\"$1 style=\"background:transparent;color:#222;border:none;outline:none;font:12px Helvetica;padding:2px 4px;box-sizing:border-box;\">"];
        }
        if (!bhWidgetResourcesDir()) {
            NSRegularExpression *reDrop =
                [NSRegularExpression regularExpressionWithPattern:@"<script\\b[^>]*bhwdgt://wres/[^>]*>\\s*</script>"
                                                          options:NSRegularExpressionCaseInsensitive
                                                            error:nil];
            [reDrop replaceMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:@""];
        }
    }

    if (isJS && [s rangeOfString:@"_-+"].location != NSNotFound) {
        [s replaceOccurrencesOfString:@"_-+" withString:@"_\\-+" options:0 range:NSMakeRange(0, s.length)];
    }

    if (!module.length) return [s dataUsingEncoding:NSUTF8StringEncoding];

    NSString *base = relPath.lastPathComponent;
    if (isJS) {
        if ([module isEqualToString:@"Google"] && [base caseInsensitiveCompare:@"Google.js"] == NSOrderedSame) {
            [s replaceOccurrencesOfString:@"http://www.google.com/search?q="
                               withString:@"https://www.google.com/search?q="
                                  options:0
                                    range:NSMakeRange(0, s.length)];
            [s replaceOccurrencesOfString:@"+ value +"
                               withString:@"+ encodeURIComponent(value) +"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
        } else if ([module isEqualToString:@"Weather"] &&
                   [base caseInsensitiveCompare:@"Weather.js"] == NSOrderedSame) {
            // Avoid Apple's global `location` colliding with window.location in modern WebKit
            NSRegularExpression *reLoc = [NSRegularExpression regularExpressionWithPattern:
                    @"(\"(?:\\\\.|[^\"\\\\])*\"|'(?:\\\\.|[^'\\\\])*'|//[^\\n]*|/\\*[\\s\\S]*?\\*/)|\\blocation\\b"
                                                                                   options:0
                                                                                     error:nil];
            NSMutableString *out = [NSMutableString stringWithCapacity:s.length + 256];
            __block NSUInteger last = 0;
            [reLoc enumerateMatchesInString:s
                                    options:0
                                      range:NSMakeRange(0, s.length)
                                 usingBlock:^(NSTextCheckingResult *m, NSMatchingFlags flags, BOOL *stop) {
                                   [out appendString:[s substringWithRange:NSMakeRange(last, m.range.location - last)]];
                                   if ([m rangeAtIndex:1].location != NSNotFound)
                                       [out appendString:[s substringWithRange:m.range]];
                                   else
                                       [out appendString:@"twDisplayedCity"];
                                   last = NSMaxRange(m.range);
                                 }];
            [out appendString:[s substringFromIndex:last]];
            s = out;
        } else if ([module isEqualToString:@"Translation"] &&
                   [base caseInsensitiveCompare:@"Translation.js"] == NSOrderedSame) {
            [s replaceOccurrencesOfString:@"http://www.systransoft.com"
                               withString:@"https://mymemory.translated.net"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
        } else if ([module isEqualToString:@"Phone Book"] &&
                   [base caseInsensitiveCompare:@"PhoneBook.js"] == NSOrderedSame) {
            [s replaceOccurrencesOfString:@"addressSpansContainer.setAttribute(\"maplink\", mapURL );"
                               withString:
                                   @"addressSpansContainer.setAttribute(\"maplink\", singleResult.mapLink || mapURL );"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
            [s replaceOccurrencesOfString:@"phoneSpan.innerText = singleResult.phone;"
                               withString:@"phoneSpan.innerText = singleResult.phone || 'Not listed';"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
            [s replaceOccurrencesOfString:@"\"http://www.daplus.us\""
                               withString:@"\"https://www.openstreetmap.org/copyright\""
                                  options:0
                                    range:NSMakeRange(0, s.length)];
        } else if ([module isEqualToString:@"Flight Tracker"] &&
                   [base caseInsensitiveCompare:@"FlightTracker.js"] == NSOrderedSame) {
            [s replaceOccurrencesOfString:@"http://www.flytecomm.com"
                               withString:@"https://aviationstack.com"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
            for (NSString *attr in @[ @"code", @"departCity", @"arriveCity" ]) {
                NSString *oldA = [@"flightToTrack[0].children[0]." stringByAppendingString:attr];
                NSString *newA = [NSString stringWithFormat:@"flightToTrack[0].children[0].getAttribute('%@')", attr];
                [s replaceOccurrencesOfString:oldA withString:newA options:0 range:NSMakeRange(0, s.length)];
            }
        } else if ([module isEqualToString:@"Stocks"] && [base caseInsensitiveCompare:@"Stocks.js"] == NSOrderedSame) {
            [s replaceOccurrencesOfString:@"120000" withString:@"900000" options:0 range:NSMakeRange(0, s.length)];
            [s replaceOccurrencesOfString:@"http://api.apple.go.yahoo.com/appledwf/q?s="
                               withString:@"https://finance.yahoo.com/quote/"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
            [s replaceOccurrencesOfString:@"http://api.apple.go.yahoo.com/appledwf/"
                               withString:@"https://finance.yahoo.com/"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
        } else if ([module isEqualToString:@"Unit Converter"] &&
                   [base caseInsensitiveCompare:@"UnitConverter.js"] == NSOrderedSame) {
            [s replaceOccurrencesOfString:@"http://api.apple.go.yahoo.com/appledwuc/"
                               withString:@"https://frankfurter.dev/"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
            [s replaceOccurrencesOfString:@"http://info.yahoo.com/legal/us/yahoo/utos/utos-173.html"
                               withString:@"https://frankfurter.dev/"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
        }
    } else if (isXSL && [module isEqualToString:@"Business"] &&
               [base caseInsensitiveCompare:@"PhoneBook.xsl"] == NSOrderedSame) {
        [s replaceOccurrencesOfString:@"<xsl:value-of select=\"$phone\"/>"
                           withString:
                               @"<xsl:choose><xsl:when test=\"string-length($rawPhone)&gt;0\"><xsl:value-of select=\"$phone\"/></xsl:when><xsl:otherwise>Not listed</xsl:otherwise></xsl:choose>"
                              options:0
                                range:NSMakeRange(0, s.length)];
    } else if (isHTML && ![module isEqualToString:@"Google"]) {
        if ([module isEqualToString:@"Weather"]) {
            [s replaceOccurrencesOfString:
                    @"<img id='accuweather' src='Images/accuweather.png' onclick='goToAccuWeather(event);'></img>"
                               withString:
                                   @"<div id='accuweather' style='color:white;font:11px Helvetica;cursor:pointer;' onclick='goToAccuWeather(event);'>Open-Meteo.com</div>"
                                  options:0
                                    range:NSMakeRange(0, s.length)];
        } else if ([module isEqualToString:@"Movies"]) {
            NSString *ms = [NSString
                stringWithContentsOfFile:[bhRestorerDir() stringByAppendingPathComponent:@"movies-settings.html"]
                                encoding:NSUTF8StringEncoding
                                   error:nil];
            if (ms.length)
                [s replaceOccurrencesOfString:@"<div id=\"doneButton\"></div>"
                                   withString:[ms stringByAppendingString:@"<div id=\"doneButton\"></div>"]
                                      options:0
                                        range:NSMakeRange(0, s.length)];
        } else if ([module isEqualToString:@"Flight Tracker"]) {
            NSString *fset =
                @"<div style=\"position:absolute;left:32px;top:62px;width:345px;color:white;font:11px Helvetica;\">"
                @"<label for=\"tw-flight-key\">Aviationstack API key</label>"
                @"<input id=\"tw-flight-key\" type=\"password\" autocomplete=\"off\" style=\"display:block;margin-top:5px;width:339px;height:20px;font:12px Helvetica;\" />"
                @"<div id=\"tw-flight-key-status\" style=\"margin-top:7px;font-size:10px;\">Loading key settings...</div>"
                @"<a id=\"tw-flight-key-clear\" href=\"#\" onclick=\"twFlightClearKey();return false;\" style=\"display:none;position:absolute;right:0;top:54px;color:#ddd;\">Remove key</a></div>"
                @"<a href=\"#\" onclick=\"widget.openURL('https://aviationstack.com/signup/free');return false;\" style=\"position:absolute;left:32px;top:151px;color:white;font:11px Helvetica;\">Get a free API key</a>";
            [s replaceOccurrencesOfString:@"<div id='done-button'></div>"
                               withString:[fset stringByAppendingString:@"<div id='done-button'></div>"]
                                  options:0
                                    range:NSMakeRange(0, s.length)];
        }
        NSDictionary *credits = @{
            @"People" : @[ @"backlogo", @"Whitepages", @"clickOnProvider();" ],
            @"Business" : @[ @"logo", @"OpenStreetMap", @"widget.openURL(getVendorHomepageUrl());" ],
            @"Movies" : @[ @"fandangoLogo", @"Apple Movies", @"logoClicked(event);" ],
            @"Phone Book" : @[ @"backlogo", @"&copy; OpenStreetMap contributors", @"clickOnProvider();" ],
            @"Translation" : @[ @"backlogo", @"MyMemory", @"clickOnProvider();" ],
            @"Flight Tracker" : @[ @"backlogo", @"Aviationstack", @"backsideLogoClicked();" ],
            @"Ski Report" : @[ @"logo", @"Open-Meteo", @"goToAccuWeather(event);" ],
        };
        NSArray *cr = credits[module];
        if (cr) {
            NSString *pat = [NSString stringWithFormat:@"<img\\b(?=[^>]*\\bid=['\"]%@['\"])[^>]*>(?:</img>)?", cr[0]];
            NSRegularExpression *reCr =
                [NSRegularExpression regularExpressionWithPattern:pat
                                                          options:NSRegularExpressionCaseInsensitive
                                                            error:nil];
            NSString *rep = [NSString stringWithFormat:
                    @"<div id=\"%@\" onclick=\"%@\" style=\"font:11px Helvetica;color:white;cursor:pointer;\">%@</div>",
                cr[0], cr[2], cr[1]];
            [reCr replaceMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:rep];
        }
        // Inject Dashboard Widget Restorer adapters right before </head>
        NSMutableArray<NSString *> *files = [NSMutableArray arrayWithObjects:@"common.js", @"transport.js", nil];
        if ([module isEqualToString:@"Weather"])
            [files addObjectsFromArray:@[ @"weather-sl-pre.js", @"weather.js", @"weather-sl.js" ]];
        else if ([module isEqualToString:@"Stocks"])
            [files addObjectsFromArray:@[ @"stocks.js", @"stocks-sl.js" ]];
        else if ([module isEqualToString:@"Unit Converter"])
            [files addObjectsFromArray:@[ @"currency.js" ]];
        else if ([module isEqualToString:@"Ski Report"])
            [files addObjectsFromArray:@[ @"geo.js", @"ski.js" ]];
        else if ([module isEqualToString:@"Business"])
            [files addObjectsFromArray:@[ @"geo.js", @"business.js", @"business-sl.js" ]];
        else if ([module isEqualToString:@"Phone Book"])
            [files addObjectsFromArray:@[ @"geo.js", @"business.js" ]];
        else if ([module isEqualToString:@"Flight Tracker"])
            [files addObjectsFromArray:@[ @"airports.js", @"flight-combo.js", @"flight.js" ]];
        else if ([module isEqualToString:@"ESPN"])
            [files addObjectsFromArray:@[ @"espn.js" ]];
        else if ([module isEqualToString:@"Translation"])
            [files addObjectsFromArray:@[ @"geo.js", @"translation.js" ]];
        else if ([module isEqualToString:@"Movies"])
            [files addObjectsFromArray:@[ @"geo.js", @"movies.js", @"movies-cinema.js" ]];
        else if ([module isEqualToString:@"People"])
            [files addObjectsFromArray:@[ @"geo.js", @"people.js" ]];

        NSMutableString *inj = [NSMutableString string];
        for (NSString *f in files) {
            [inj appendFormat:
                    @"<script type=\"text/javascript\" src=\"bhwdgt://restorer/%@\" charset=\"utf-8\"></script>\n", f];
        }
        NSRange hr = [s rangeOfString:@"</head>" options:NSCaseInsensitiveSearch];
        if (hr.location != NSNotFound)
            [s insertString:inj atIndex:hr.location];
        else
            [s appendString:inj];
    }
    return [s dataUsingEncoding:NSUTF8StringEncoding];
}

// ---- Native NSURLSession (TLS 1.3) implementation of tw-fetch routes ----
static void bhTwFetch(NSArray *rawArgs, void (^done)(BOOL ok, NSString *payload)) {
    NSMutableArray<NSString *> *args = [NSMutableArray array];
    for (id a in rawArgs) [args addObject:[a description]];
    if (args.count < 1) {
        done(NO, @"Missing route");
        return;
    }
    NSString *route = args[0];
    NSString *urlStr = nil;
    NSString *bearer = nil;
    NSTimeInterval ttl = 300;
    BOOL mediaRoute = NO;

    if ([route isEqualToString:@"geocode"] && args.count == 2) {
        urlStr = [NSString
            stringWithFormat:@"https://geocoding-api.open-meteo.com/v1/search?name=%@&count=20&language=en&format=json",
            args[1]];
        ttl = 86400;
    } else if (([route isEqualToString:@"forecast"] || [route isEqualToString:@"ski"]) && args.count == 3) {
        if ([route isEqualToString:@"ski"])
            urlStr = [NSString stringWithFormat:
                    @"https://api.open-meteo.com/v1/forecast?latitude=%@&longitude=%@&current=temperature_2m,weather_code&hourly=snow_depth&daily=snowfall_sum,temperature_2m_max,temperature_2m_min&timezone=auto&forecast_days=5",
                args[1], args[2]];
        else
            urlStr = [NSString stringWithFormat:
                    @"https://api.open-meteo.com/v1/forecast?latitude=%@&longitude=%@&current=temperature_2m,weather_code,is_day&daily=weather_code,temperature_2m_max,temperature_2m_min,sunrise,sunset&temperature_unit=fahrenheit&timezone=auto&forecast_days=7",
                args[1], args[2]];
        ttl = 900;
    } else if ([route isEqualToString:@"currency"] && args.count == 1) {
        urlStr = @"https://api.frankfurter.dev/v2/rates?base=USD";
        ttl = 21600;
    } else if ([route isEqualToString:@"stock-search"] && args.count == 2) {
        urlStr = [NSString
            stringWithFormat:@"https://query1.finance.yahoo.com/v1/finance/search?q=%@&quotesCount=10&newsCount=0",
            args[1]];
        ttl = 3600;
    } else if ([route isEqualToString:@"stock"] && args.count == 3) {
        NSString *rng = args[2];
        NSString *iv = [rng isEqualToString:@"1d"] ? @"5m" : ([rng isEqualToString:@"5d"] ? @"30m" : @"1d");
        urlStr =
            [NSString stringWithFormat:@"https://query1.finance.yahoo.com/v8/finance/chart/%@?interval=%@&range=%@",
                args[1], iv, rng];
        ttl = 900;
    } else if ([route isEqualToString:@"business-search"] && (args.count == 4 || args.count == 5)) {
        double lat = [args[2] doubleValue], lon = [args[3] doubleValue], dy = 0.05, dx = 0.05;
        if (args.count == 5 && [args[4] doubleValue] > 0) {
            dy = [args[4] doubleValue] * 1.609344 / 111.32;
            dx = dy / fmax(0.01, cos(lat * M_PI / 180.0));
        }
        urlStr = [NSString
            stringWithFormat:@"https://photon.komoot.io/api/?q=%@&lat=%@&lon=%@&limit=20&bbox=%.6f,%.6f,%.6f,%.6f",
            args[1], args[2], args[3], fmax(-180, lon - dx), fmax(-90, lat - dy), fmin(180, lon + dx),
            fmin(90, lat + dy)];
        ttl = 3600;
    } else if ([route isEqualToString:@"place-geocode"] && args.count == 2) {
        urlStr = [NSString stringWithFormat:@"https://photon.komoot.io/api/?q=%@&limit=10", args[1]];
        ttl = 86400;
    } else if ([route isEqualToString:@"places"] && args.count == 4) {
        NSString *kind = args[1];
        NSString *tag = [kind isEqualToString:@"hotel"]
                            ? @"tourism"
                            : ([kind isEqualToString:@"supermarket"] ? @"shop" : @"amenity");
        urlStr = [NSString stringWithFormat:
                @"https://overpass-api.de/api/interpreter?data=%%5Bout%%3Ajson%%5D%%5Btimeout%%3A20%%5D%%3Bnwr%%28around%%3A3000%%2C%@%%2C%@%%29%%5B%%22%@%%22%%3D%%22%@%%22%%5D%%3Bout%%20tags%%20center%%2020%%3B",
            args[2], args[3], tag, kind];
        ttl = 3600;
    } else if ([route isEqualToString:@"flight-query"] && args.count == 5) {
        NSString *key = bhReadServiceKey(@"aviationstack");
        if (!key) {
            done(NO, @"Optional Aviationstack API key required. Flip the widget over to add a free key.");
            return;
        }
        NSMutableString *u =
            [NSMutableString stringWithFormat:@"https://api.aviationstack.com/v1/flights?access_key=%@&limit=20", key];
        if (![args[1] isEqualToString:@"-"])
            [u appendFormat:@"&airline_%@=%@", args[1].length == 3 ? @"icao" : @"iata", args[1]];
        if (![args[2] isEqualToString:@"-"]) [u appendFormat:@"&flight_number=%@", args[2]];
        if (![args[3] isEqualToString:@"-"]) [u appendFormat:@"&dep_iata=%@", args[3]];
        if (![args[4] isEqualToString:@"-"]) [u appendFormat:@"&arr_iata=%@", args[4]];
        urlStr = u;
        ttl = 1800;
    } else if ([route isEqualToString:@"flight"] && args.count == 2) {
        NSString *key = bhReadServiceKey(@"aviationstack");
        if (!key) {
            done(NO, @"Flight tracking needs your optional free Aviationstack key. Flip the widget over to add one.");
            return;
        }
        urlStr = [NSString
            stringWithFormat:@"https://api.aviationstack.com/v1/flights?access_key=%@&flight_iata=%@&limit=10", key,
            args[1]];
        ttl = 1800;
    } else if ([route isEqualToString:@"sports"] && args.count == 2) {
        NSString *lg = args[1];
        NSString *sp = [lg isEqualToString:@"nfl"]
                           ? @"football"
                           : ([lg isEqualToString:@"nba"] ? @"basketball"
                                                          : ([lg isEqualToString:@"mlb"] ? @"baseball" : @"hockey"));
        urlStr = [NSString stringWithFormat:@"https://site.api.espn.com/apis/site/v2/sports/%@/%@/scoreboard", sp, lg];
        ttl = 300;
    } else if ([route isEqualToString:@"espn"] && args.count == 3) {
        NSString *lg = args[1], *ep = args[2], *sp = nil;
        if ([lg isEqualToString:@"nfl"] || [lg isEqualToString:@"college-football"])
            sp = @"football";
        else if ([lg isEqualToString:@"mlb"])
            sp = @"baseball";
        else if ([lg isEqualToString:@"nhl"])
            sp = @"hockey";
        else if ([lg isEqualToString:@"nba"] || [lg isEqualToString:@"wnba"] ||
                 [lg isEqualToString:@"mens-college-basketball"] || [lg isEqualToString:@"womens-college-basketball"])
            sp = @"basketball";
        if (!sp) {
            done(NO, @"Unsupported ESPN league");
            return;
        }
        urlStr = [NSString stringWithFormat:@"https://site.api.espn.com/apis/site/v2/sports/%@/%@/%@", sp, lg, ep];
        ttl = 300;
    } else if ([route isEqualToString:@"cinema"] && args.count == 4) {
        NSString *key = bhReadServiceKey(@"cinema");
        if (!key) {
            done(NO, @"Add a free API Cinema key in Movies settings for local showtimes.");
            return;
        }
        bearer = key;
        urlStr = [NSString stringWithFormat:
                @"https://api.api-cinema.com/v1/showtimes?near=%@,%@&radius_km=25&date=%@&include=movie,cinema&limit=100",
            args[1], args[2], args[3]];
        ttl = 1800;
    } else if ([route isEqualToString:@"movies"] && args.count == 1) {
        urlStr = @"https://itunes.apple.com/us/rss/topmovies/limit=25/json";
        ttl = 21600;
    } else if ([route isEqualToString:@"movie-search"] && args.count == 2) {
        urlStr = [NSString
            stringWithFormat:@"https://itunes.apple.com/search?term=%@&entity=movie&country=us&limit=25", args[1]];
        ttl = 21600;
    } else if ([route isEqualToString:@"movie-media"] && args.count == 2) {
        NSString *decoded = [args[1] stringByRemovingPercentEncoding];
        NSArray *allowed = @[
            @"https://images.fandango.com/ImageRenderer/", @"https://image.tmdb.org/t/p/",
            @"https://video-ssl.itunes.apple.com/", @"https://is1-ssl.mzstatic.com/", @"https://is2-ssl.mzstatic.com/",
            @"https://is3-ssl.mzstatic.com/", @"https://is4-ssl.mzstatic.com/", @"https://is5-ssl.mzstatic.com/"
        ];
        BOOL ok = NO;
        for (NSString *p in allowed)
            if ([decoded hasPrefix:p]) {
                ok = YES;
                break;
            }
        if (!ok) {
            done(NO, @"Disallowed media host");
            return;
        }
        urlStr = decoded;
        mediaRoute = YES;
        ttl = 86400;
    } else if ([route isEqualToString:@"translate"] && args.count == 4) {
        urlStr = [NSString stringWithFormat:@"https://api.mymemory.translated.net/get?q=%@&langpair=%@%%7C%@", args[1],
            args[2], args[3]];
        ttl = 86400;
    } else {
        done(NO, @"Unknown route");
        return;
    }

    NSURL *url = [NSURL URLWithString:urlStr];
    if (!url) {
        done(NO, @"Invalid URL");
        return;
    }

    // FNV-1a cache filename matching tw-fetch
    const char *utf8 = urlStr.UTF8String;
    uint32_t h = 2166136261u;
    for (size_t i = 0; utf8 && utf8[i]; i++) {
        h ^= (uint8_t)utf8[i];
        h *= 16777619u;
    }
    NSString *ext = mediaRoute ? ([urlStr hasPrefix:@"https://video-"] ? @"m4v" : @"png") : @"json";
    NSString *fname = [NSString stringWithFormat:@"cache-%08x.%@", h, ext];
    NSString *cachePath = [bhTWCachesDir() stringByAppendingPathComponent:fname];

    NSDictionary *attrs = [[NSFileManager defaultManager] attributesOfItemAtPath:cachePath error:nil];
    NSDate *mtime = attrs[NSFileModificationDate];
    if (mtime && [[NSDate date] timeIntervalSinceDate:mtime] < ttl && [attrs[NSFileSize] unsignedLongLongValue] > 0) {
        if (mediaRoute) {
            NSString *j = [NSString stringWithFormat:@"{\"path\":\"%@\",\"url\":\"bhwdgt://twcache/%@\",\"length\":%@}",
                cachePath, fname, attrs[NSFileSize]];
            done(YES, j);
            return;
        }
        NSString *cached = [NSString stringWithContentsOfFile:cachePath encoding:NSUTF8StringEncoding error:nil];
        if (cached.length > 0) {
            done(YES, cached);
            return;
        }
    }

    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
                                                       cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                   timeoutInterval:25.0];
    [req setValue:@"BehistunPanel/1.0 (DashboardWidgetRestorer)" forHTTPHeaderField:@"User-Agent"];
    if (bearer.length) [req setValue:[@"Bearer " stringByAppendingString:bearer] forHTTPHeaderField:@"Authorization"];

    [[[NSURLSession sharedSession]
        dataTaskWithRequest:req
          completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
            NSInteger code =
                [resp isKindOfClass:[NSHTTPURLResponse class]] ? ((NSHTTPURLResponse *)resp).statusCode : 0;
            if (err || code != 200 || data.length == 0) {
                NSString *msg =
                    [NSString stringWithFormat:@"HTTPS service unavailable (HTTP %ld). Retry later.", (long)code];
                dispatch_async(dispatch_get_main_queue(), ^{ done(NO, msg); });
                return;
            }
            [data writeToFile:cachePath atomically:YES];
            if (mediaRoute) {
                NSString *j =
                    [NSString stringWithFormat:@"{\"path\":\"%@\",\"url\":\"bhwdgt://twcache/%@\",\"length\":%lu}",
                        cachePath, fname, (unsigned long)data.length];
                dispatch_async(dispatch_get_main_queue(), ^{ done(YES, j); });
            } else {
                NSString *str = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding]
                                    ?: [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
                dispatch_async(dispatch_get_main_queue(), ^{ done(str != nil, str ?: @"Invalid response"); });
            }
          }] resume];
}

// ---- Native JS shims for Intel-only Snow Leopard .widgetplugin bundles ----
static NSString *bhApplePluginShimsJS(void) {
    return @"  // Snow Leopard World Clock (WorldClock.widgetplugin -> window.TimeZoneInfo)\n"
           @"  if (typeof window.TimeZoneInfo === 'undefined') {\n"
           @"    function _tzOffsetMin(tz) {\n"
           @"      try {\n"
           @"        var now = new Date();\n"
           @"        var s = now.toLocaleString('en-US', { timeZone: tz });\n"
           @"        var utc = now.toLocaleString('en-US', { timeZone: 'UTC' });\n"
           @"        return Math.round((new Date(s).getTime() - new Date(utc).getTime()) / 60000);\n"
           @"      } catch(e) { return -new Date().getTimezoneOffset(); }\n"
           @"    }\n"
           @"    window.TimeZoneInfo = {\n"
           @"      getDefaultTimeZoneOffset: function() { return -new Date().getTimezoneOffset(); },\n"
           @"      getTimezoneOffsetForTimezoneName: function(tz) { return _tzOffsetMin(tz); },\n"
           @"      getDefaultContinentName: function() {\n"
           @"        try { return Intl.DateTimeFormat().resolvedOptions().timeZone.split('/')[0] || 'America'; } catch(e) { return 'America'; }\n"
           @"      },\n"
           @"      getDefaultGeoID: function() { return 0; },\n"
           @"      currentTimeForTimeZone: function(tz) {\n"
           @"        try {\n"
           @"          var now = new Date();\n"
           @"          var parts = new Intl.DateTimeFormat('en-US', { timeZone: tz, hour12: false, hour: '2-digit', minute: '2-digit', second: '2-digit' }).formatToParts(now);\n"
           @"          var h=0, m=0, s=0;\n"
           @"          for (var i=0;i<parts.length;i++) { if(parts[i].type==='hour') h=+parts[i].value%24; if(parts[i].type==='minute') m=+parts[i].value; if(parts[i].type==='second') s=+parts[i].value; }\n"
           @"          return h * 10000 + m * 100 + s;\n"
           @"        } catch(e) { var d = new Date(); return d.getHours() * 10000 + d.getMinutes() * 100 + d.getSeconds(); }\n"
           @"      }\n"
           @"    };\n"
           @"  }\n"
           @"  // Snow Leopard Unit Converter (ConverterPlugin.widgetplugin -> window.ConverterPlugin)\n"
           @"  if (typeof window.ConverterPlugin === 'undefined') {\n"
           @"    window.ConverterPlugin = {\n"
           @"      currencyNameForCode: function(c) {\n"
           @"        try { return new Intl.DisplayNames(['en'], { type: 'currency' }).of(c) || c; } catch(e) { return c; }\n"
           @"      },\n"
           @"      currencySymbolForCode: function(c) {\n"
           @"        try {\n"
           @"          var ps = new Intl.NumberFormat('en-US', { style: 'currency', currency: c }).formatToParts(0);\n"
           @"          for (var i=0;i<ps.length;i++) if (ps[i].type === 'currency') return ps[i].value;\n"
           @"        } catch(e) {}\n"
           @"        return c;\n"
           @"      },\n"
           @"      currentTimeString: function() { return new Date().toLocaleTimeString([], { hour: 'numeric', minute: '2-digit' }); },\n"
           @"      formattedStringForCurrencyValue: function(v, c) {\n"
           @"        var n = Number(v); if (!isFinite(n)) return '0';\n"
           @"        try { return new Intl.NumberFormat('en-US', { minimumFractionDigits: 2, maximumFractionDigits: 2 }).format(n); } catch(e) { return n.toFixed(2); }\n"
           @"      },\n"
           @"      formattedStringForValue: function(v) {\n"
           @"        var n = Number(v); if (!isFinite(n)) return '0';\n"
           @"        return n.toLocaleString('en-US', { maximumFractionDigits: 6 });\n"
           @"      },\n"
           @"      isUserTimeFormatTwelveHours: function() { return true; },\n"
           @"      valueForFormattedString: function(s) { var n = parseFloat(String(s || '').replace(/,/g, '')); return isFinite(n) ? n : 0; }\n"
           @"    };\n"
           @"  }\n"
           @"  // Snow Leopard Translation (Translation.widgetplugin -> window.TranslationEncoder)\n"
           @"  if (typeof window.TranslationEncoder === 'undefined') {\n"
           @"    window.TranslationEncoder = {\n"
           @"      beep: function() {},\n"
           @"      encodedStringForString: function(s) { return encodeURIComponent(String(s || '')); },\n"
           @"      linesNeededToFitText: function(s, f, sz, w) { var t = String(s || ''); return Math.max(1, t.split(/\\n/).length + Math.floor(t.length / Math.max(12, Math.floor((w || 240) / ((sz || 13) * 0.55))))); },\n"
           @"      localizedNameForLanguage: function(c) {\n"
           @"        try { return new Intl.DisplayNames(['en'], { type: 'language' }).of(c) || c; } catch(e) { return c; }\n"
           @"      },\n"
           @"      textTrimmedToFitLineCount: function(s) { return String(s || ''); },\n"
           @"      userLanguagesByPreference: function() { return ['English']; }\n"
           @"    };\n"
           @"  }\n"
           @"  // Snow Leopard iCal (Calendar.widgetplugin -> window.Calendar)\n"
           @"  if (typeof window.Calendar === 'undefined') {\n"
           @"    var _cDays = ['Sunday','Monday','Tuesday','Wednesday','Thursday','Friday','Saturday'];\n"
           @"    var _cNarrow = ['S','M','T','W','T','F','S'];\n"
           @"    var _cMonths = ['January','February','March','April','May','June','July','August','September','October','November','December'];\n"
           @"    function _toD(d) { return (d instanceof Date) ? new Date(d.getTime()) : new Date(d || Date.now()); }\n"
           @"    window.Calendar = {\n"
           @"      firstWeekday: function() { return 0; },\n"
           @"      localizedWideDayOfWeekNameForIndex: function(i) { return _cDays[((i % 7) + 7) % 7]; },\n"
           @"      localizedNarrowDayOfWeekNameForIndex: function(i) { return _cNarrow[((i % 7) + 7) % 7]; },\n"
           @"      localizedWideMonthNameAndYearNumberForDate: function(d) { var x = _toD(d); return _cMonths[x.getMonth()] + ' ' + x.getFullYear(); },\n"
           @"      firstDayOfMonthForDate: function(d) { var x = _toD(d); return new Date(x.getFullYear(), x.getMonth(), 1).getTime(); },\n"
           @"      getLimitOfUnitForBiggerUnitForDate: function(u, b, d) {\n"
           @"        var x = _toD(d);\n"
           @"        if (u === 4 || u === 16 || u === 'day') return new Date(x.getFullYear(), x.getMonth() + 1, 0).getDate();\n"
           @"        return 12;\n"
           @"      },\n"
           @"      getUnitForDate: function(u, d) {\n"
           @"        var x = _toD(d);\n"
           @"        if (u === 2) return x.getFullYear();\n"
           @"        if (u === 3) return x.getMonth() + 1;\n"
           @"        if (u === 4) return x.getDate();\n"
           @"        if (u === 5) return x.getHours();\n"
           @"        if (u === 6) return x.getMinutes();\n"
           @"        if (u === 7) return x.getSeconds();\n"
           @"        if (u === 9) return x.getDay() + 1;\n"
           @"        return x.getDate();\n"
           @"      },\n"
           @"      getUnitForDateAsString: function(u, d) { return String(window.Calendar.getUnitForDate(u, d)); },\n"
           @"      addDeltaForUnitToDate: function(delta, u, d) {\n"
           @"        var x = _toD(d);\n"
           @"        if (u === 2) x.setFullYear(x.getFullYear() + delta);\n"
           @"        else if (u === 3) x.setMonth(x.getMonth() + delta);\n"
           @"        else x.setDate(x.getDate() + delta);\n"
           @"        return x.getTime();\n"
           @"      },\n"
           @"      loadUpcomingCalEvents: function() {},\n"
           @"      numUpcomingCalEvents: function() { return 0; },\n"
           @"      htmlForUpcomingCalEventAtIndex: function() { return ''; },\n"
           @"      startListeningForChanges: function() {},\n"
           @"      stopListeningForChanges: function() {}\n"
           @"    };\n"
           @"  }\n"
           @"  // Snow Leopard iTunes (iTunes.widgetplugin -> window.iTunes)\n"
           @"  if (typeof window.iTunes === 'undefined') {\n"
           @"    window.iTunes = {\n"
           @"      update: function(){}, isPlaying: function(){ return false; }, currentTitle: function(){ return ''; },\n"
           @"      duration: function(){ return 0; }, playerPosition: function(){ return 0; }, volume: function(){ return 50; },\n"
           @"      shuffle: function(){ return false; }, songRepeat: function(){ return 0; },\n"
           @"      playlistCount: function(){ return 0; }, currentPlaylistIndex: function(){ return 0; }, playlistNameForIndex: function(){ return ''; },\n"
           @"      fetchPlaylists: function(){}, playPause: function(){}, next: function(){}, previous: function(){},\n"
           @"      setVolume: function(){}, setPlayPosition: function(){}, setShuffle: function(){}, setRepeat: function(){},\n"
           @"      setCurrentPlaylist: function(){}, playPlaylist: function(){}\n"
           @"    };\n"
           @"  }\n"
           @"  // WebKit's old canvas call (Flight Tracker's map)\n"
           @"  if (!CanvasRenderingContext2D.prototype.drawImageFromRect) CanvasRenderingContext2D.prototype.drawImageFromRect = function(img, sx, sy, sw, sh, dx, dy, dw, dh, op) {\n"
           @"    var o = this.globalCompositeOperation; if (op) this.globalCompositeOperation = op;\n"
           @"    this.drawImage(img, sx, sy, sw, sh, dx, dy, dw, dh); this.globalCompositeOperation = o;\n"
           @"  };\n"
           @"  // Compat methods for People <embed> -> <input> replacements\n"
           @"  if (typeof HTMLInputElement !== 'undefined' && !HTMLInputElement.prototype.setNextKeyView) {\n"
           @"    HTMLInputElement.prototype.setNextKeyView = function(){};\n"
           @"    HTMLInputElement.prototype.setItems = function(){};\n"
           @"    HTMLInputElement.prototype.setSelectedItem = function(v){ if (v !== undefined) this.value = String(v); };\n"
           @"    HTMLInputElement.prototype.setValue = function(v){ this.value = (v === null || v === undefined) ? '' : String(v); };\n"
           @"    HTMLInputElement.prototype.getValue = function(){ return this.value; };\n"
           @"  }\n";
}
