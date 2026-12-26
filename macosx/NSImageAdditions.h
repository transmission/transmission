// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import <AppKit/AppKit.h>

@interface NSImage (NSImageAdditions)

+ (NSImage*)discIconWithColor:(NSColor*)color insetFactor:(CGFloat)insetFactor;
/// An SF Symbol centered on an opaque rounded tile. `fill` tints the tile.
+ (NSImage*)tileWithSymbol:(NSString*)symbol
                        size:(CGFloat)size
                cornerRadius:(CGFloat)cornerRadius
                   tintColor:(NSColor*)tintColor
                        fill:(NSColor*)fill
    accessibilityDescription:(NSString*)description;
- (NSImage*)imageWithColor:(NSColor*)color;

@end
