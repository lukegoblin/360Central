// Generates macos/AppIcon.icns programmatically using CoreGraphics/AppKit PNG chunks
// (16px through 1024px) for the 360Central.app macOS bundle.

#import <Cocoa/Cocoa.h>
#import <stdint.h>

static void drawIconAtSize(CGFloat size) {
    NSRect rect = NSMakeRect(0, 0, size, size);
    CGFloat pad = size * 0.08;
    NSRect cardRect = NSInsetRect(rect, pad, pad);
    CGFloat corner = size * 0.21;

    NSBezierPath *card = [NSBezierPath bezierPathWithRoundedRect:cardRect xRadius:corner yRadius:corner];

    [NSGraphicsContext saveGraphicsState];
    [card addClip];

    NSGradient *bgGrad = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithSRGBRed:0.051 green:0.067 blue:0.090 alpha:1.0]
                                                       endingColor:[NSColor colorWithSRGBRed:0.098 green:0.125 blue:0.165 alpha:1.0]];
    [bgGrad drawInRect:cardRect angle:-60.0];

    NSColor *glowCenter = [NSColor colorWithSRGBRed:0.247 green:0.725 blue:0.314 alpha:0.22];
    NSColor *glowEdge = [NSColor colorWithSRGBRed:0.247 green:0.725 blue:0.314 alpha:0.0];
    NSGradient *glow = [[NSGradient alloc] initWithStartingColor:glowCenter endingColor:glowEdge];
    [glow drawFromCenter:NSMakePoint(size * 0.5, size * 0.52) radius:0.0
                toCenter:NSMakePoint(size * 0.5, size * 0.52) radius:size * 0.44
                 options:0];

    [NSGraphicsContext restoreGraphicsState];

    [[NSColor colorWithSRGBRed:0.22 green:0.26 blue:0.31 alpha:0.95] setStroke];
    [card setLineWidth:MAX(1.0, size * 0.018)];
    [card stroke];

    CGFloat ringRadius = size * 0.255;
    NSPoint center = NSMakePoint(size * 0.5, size * 0.5);
    NSRect ringRect = NSMakeRect(center.x - ringRadius, center.y - ringRadius, ringRadius * 2.0, ringRadius * 2.0);
    NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:ringRect];
    NSColor *xboxGreen = [NSColor colorWithSRGBRed:0.247 green:0.725 blue:0.314 alpha:1.0];
    [xboxGreen setStroke];
    [ring setLineWidth:MAX(1.5, size * 0.055)];
    [ring stroke];

    NSBezierPath *xPath = [NSBezierPath bezierPath];
    CGFloat r = ringRadius * 0.68;
    [xPath moveToPoint:NSMakePoint(center.x - r, center.y - r)];
    [xPath lineToPoint:NSMakePoint(center.x + r, center.y + r)];
    [xPath moveToPoint:NSMakePoint(center.x + r, center.y - r)];
    [xPath lineToPoint:NSMakePoint(center.x - r, center.y + r)];
    [xPath setLineCapStyle:NSLineCapStyleRound];
    [[NSColor colorWithSRGBRed:0.902 green:0.929 blue:0.953 alpha:1.0] setStroke];
    [xPath setLineWidth:MAX(1.4, size * 0.052)];
    [xPath stroke];

    NSBezierPath *innerRim = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(ringRect, size * 0.028, size * 0.028)];
    [[NSColor colorWithSRGBRed:0.345 green:0.651 blue:1.0 alpha:0.28] setStroke];
    [innerRim setLineWidth:MAX(0.8, size * 0.012)];
    [innerRim stroke];
}

static NSImage *gMasterIcon = nil;

static NSData *renderPNG(NSInteger px) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:px
                      pixelsHigh:px
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSCalibratedRGBColorSpace
                     bytesPerRow:0
                    bitsPerPixel:0];
    if (!rep) return nil;

    NSGraphicsContext *ctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:ctx];
    ctx.imageInterpolation = NSImageInterpolationHigh;
    [[NSColor clearColor] setFill];
    NSRectFill(NSMakeRect(0, 0, px, px));
    if (gMasterIcon) {
        CGFloat size = (CGFloat)px;
        // Official macOS HIG app icon grid: 824x824 squircle on 1024x1024 canvas (matches Spotify / native apps)
        CGFloat pad = size * 0.09765625;
        NSRect cardRect = NSInsetRect(NSMakeRect(0, 0, size, size), pad, pad);
        CGFloat corner = size * 0.181;
        NSBezierPath *card = [NSBezierPath bezierPathWithRoundedRect:cardRect xRadius:corner yRadius:corner];
        [NSGraphicsContext saveGraphicsState];
        [card addClip];
        [[NSColor blackColor] setFill];
        NSRectFill(cardRect);
        CGFloat innerPad = cardRect.size.width * 0.08;
        NSRect artRect = NSInsetRect(cardRect, innerPad, innerPad);
        [gMasterIcon drawInRect:artRect
                       fromRect:NSZeroRect
                      operation:NSCompositingOperationSourceOver
                       fraction:1.0];
        [NSGraphicsContext restoreGraphicsState];
        [[NSColor colorWithSRGBRed:0.20 green:0.24 blue:0.28 alpha:0.55] setStroke];
        [card setLineWidth:MAX(1.0, size * 0.010)];
        [card stroke];
    } else {
        drawIconAtSize((CGFloat)px);
    }
    [ctx flushGraphics];
    [NSGraphicsContext restoreGraphicsState];

    return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

static void appendBigEndianU32(NSMutableData *buf, uint32_t val) {
    uint32_t be = CFSwapInt32HostToBig(val);
    [buf appendBytes:&be length:4];
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc < 2) {
            fprintf(stderr, "Usage: make_icon <output.icns>\n");
            return 1;
        }
        NSString *outPath = [NSString stringWithUTF8String:argv[1]];
        if (argc >= 3) {
            NSString *srcPng = [NSString stringWithUTF8String:argv[2]];
            gMasterIcon = [[NSImage alloc] initWithContentsOfFile:srcPng];
        }
        NSArray *chunks = @[
            @{@"tag": @"icp4", @"px": @16},
            @{@"tag": @"icp5", @"px": @32},
            @{@"tag": @"icp6", @"px": @64},
            @{@"tag": @"ic07", @"px": @128},
            @{@"tag": @"ic11", @"px": @32},
            @{@"tag": @"ic12", @"px": @64},
            @{@"tag": @"ic13", @"px": @256},
            @{@"tag": @"ic08", @"px": @256},
            @{@"tag": @"ic14", @"px": @512},
            @{@"tag": @"ic09", @"px": @512},
            @{@"tag": @"ic10", @"px": @1024},
        ];

        NSMutableData *body = [NSMutableData data];
        for (NSDictionary *c in chunks) {
            NSData *png = renderPNG([c[@"px"] integerValue]);
            if (!png) {
                fprintf(stderr, "Failed to render PNG size %ld\n", (long)[c[@"px"] integerValue]);
                return 1;
            }
            const char *tag = [c[@"tag"] UTF8String];
            [body appendBytes:tag length:4];
            appendBigEndianU32(body, (uint32_t)(8 + png.length));
            [body appendData:png];
        }

        NSMutableData *icns = [NSMutableData dataWithCapacity:8 + body.length];
        [icns appendBytes:"icns" length:4];
        appendBigEndianU32(icns, (uint32_t)(8 + body.length));
        [icns appendData:body];

        if (![icns writeToFile:outPath atomically:YES]) {
            fprintf(stderr, "Failed to write %s\n", outPath.UTF8String);
            return 1;
        }
    }
    return 0;
}
