// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import <AppKit/AppKit.h>

NSColor* secondaryLabelColorForSmallText();

// Keep the default VoiceOver modifier (Control-Option) on the primary action.
constexpr bool usesAlternateAction(NSEventModifierFlags flags)
{
    return (flags & (NSEventModifierFlagControl | NSEventModifierFlagOption)) == NSEventModifierFlagOption;
}

inline bool isAlternateClick(NSEvent* event)
{
    return (event.type == NSEventTypeLeftMouseDown || event.type == NSEventTypeLeftMouseUp) && usesAlternateAction(event.modifierFlags);
}

// A recycled file cell must still belong to the original row when its action fires.
bool isCurrentOutlineItem(NSView* view, id item);

// 0.1 precision
bool isSpeedEqual(CGFloat old_speed, CGFloat new_speed);
// 0.01 precision
bool isRatioEqual(CGFloat old_ratio, CGFloat new_ratio);
