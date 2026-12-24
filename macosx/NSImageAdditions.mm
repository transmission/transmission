// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "CocoaCompatibility.h"

#import "NSImageAdditions.h"
#import "NSApplicationAdditions.h"

@implementation NSImage (NSImageAdditions)

static CGFloat const kIconSize = 16.0;
static CGFloat const kBorderWidth = 1.25;
static CGFloat const kTileSymbolScale = 0.47;

+ (NSImage*)discIconWithColor:(NSColor*)color insetFactor:(CGFloat)insetFactor
{
    return [NSImage imageWithSize:NSMakeSize(kIconSize, kIconSize) flipped:NO drawingHandler:^BOOL(NSRect rect) {
        //shape
        rect = NSInsetRect(rect, kBorderWidth / 2 + rect.size.width * insetFactor / 2, kBorderWidth / 2 + rect.size.height * insetFactor / 2);
        NSBezierPath* bp = [NSBezierPath bezierPathWithOvalInRect:rect];
        bp.lineWidth = kBorderWidth;

        //border
        CGFloat fractionOfBlendedColor = NSApp.darkMode ? 0.15 : 0.3;
        NSColor* borderColor = [color blendedColorWithFraction:fractionOfBlendedColor ofColor:NSColor.controlTextColor];
        [borderColor setStroke];
        [bp stroke];

        //inside
        [color setFill];
        [bp fill];

        return YES;
    }];
}

+ (NSImage*)tileWithSymbol:(NSString*)symbol
                        size:(CGFloat)size
                cornerRadius:(CGFloat)cornerRadius
                   tintColor:(NSColor*)tintColor
                        fill:(NSColor*)fill
    accessibilityDescription:(NSString*)description
{
    //rows ask for the same few tiles on every refresh, and drawing one is slow
    static NSMutableDictionary<NSArray*, NSImage*>* const tiles = [NSMutableDictionary dictionary];
    NSArray* const key = @[ symbol, @(size), @(cornerRadius), tintColor, fill, description ?: @"" ];
    if (NSImage* const cached = tiles[key])
    {
        return cached;
    }

    NSImageSymbolConfiguration* config = [[NSImageSymbolConfiguration configurationWithPointSize:size * kTileSymbolScale
                                                                                          weight:NSFontWeightRegular]
        configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithPaletteColors:@[ tintColor ]]];
    NSImage* glyph = [[NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil] imageWithSymbolConfiguration:config];

    //the handler runs again for each appearance, so the system colors follow dark mode
    NSImage* tile = [NSImage imageWithSize:NSMakeSize(size, size) flipped:NO drawingHandler:^BOOL(NSRect rect) {
        NSBezierPath* path = [NSBezierPath bezierPathWithRoundedRect:rect xRadius:cornerRadius yRadius:cornerRadius];
        //the opaque base keeps the symbol legible on a selected row
        [NSColor.textBackgroundColor setFill];
        [path fill];
        [fill setFill];
        [path fill];

        NSSize const glyphSize = glyph.size;
        NSRect const glyphRect = NSMakeRect(
            NSMidX(rect) - glyphSize.width / 2,
            NSMidY(rect) - glyphSize.height / 2,
            glyphSize.width,
            glyphSize.height);
        [glyph drawInRect:glyphRect];
        return YES;
    }];
    tile.accessibilityDescription = description;
    tiles[key] = tile;
    return tile;
}

- (NSImage*)imageWithColor:(NSColor*)color
{
    NSImage* coloredImage = [self copy];

    [coloredImage lockFocus];

    [color set];

    NSSize const size = coloredImage.size;
    NSRectFillUsingOperation(NSMakeRect(0.0, 0.0, size.width, size.height), NSCompositingOperationSourceAtop);

    [coloredImage unlockFocus];

    return coloredImage;
}

@end
